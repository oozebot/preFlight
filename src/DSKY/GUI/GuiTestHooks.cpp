///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "GuiTestHooks.hpp"

#include "BedTypesDialog.hpp"
#include "Field.hpp"
#include "GLCanvas3D.hpp"
#include "GUI.hpp"
#include "GUI_App.hpp"
#include "GUI_Init.hpp"
#include "GUI_ObjectList.hpp"
#include "GUI_ObjectSettings.hpp"
#include "GUI_Preview.hpp"
#include "GuiBudget.hpp"
#include "ImGuiPureWrap.hpp"
#include "MainFrame.hpp"
#include "ModernTabBar.hpp"
#include "MsgDialog.hpp"
#include "NozzlesDialog.hpp"
#include "ObjectDataViewModel.hpp"
#include "OrcaImportDialog.hpp"
#include "Plater.hpp"
#include "PresetComboBoxes.hpp"
#include "RenderDiagnostics.hpp"
#include "RenderPassTimer.hpp"
#include "SavePresetDialog.hpp"
#include "ScenePasses.hpp"
#include "Sidebar.hpp"
#include "Tab.hpp"
#include "UnsavedChangesDialog.hpp"
#include "Widgets/ComboBox.hpp"
#include "Widgets/SpinInput.hpp"
#include "Widgets/TextInput.hpp"
#include "luminary/calibration/CalibrationWindowModel.hpp"
#include "luminary/io/png/PNGReadWrite.hpp"
#include "luminary/model/beds/MultipleBeds.hpp"
#include "luminary/presets/app_config/AppConfig.hpp"
#include "luminary/platform/crash/CrashReport.hpp"

#include <boost/filesystem.hpp>
#include <boost/nowide/fstream.hpp>

#include <imgui/imgui.h>

#include <wx/accel.h>
#include <wx/button.h>
#include <wx/checkbox.h>
#include <wx/choice.h>
#include <wx/combobox.h>
#include <wx/dataview.h>
#include <wx/dialog.h>
#include <wx/eventfilter.h>
#include <wx/frame.h>
#include <wx/glcanvas.h>
#include <wx/html/htmlwin.h>
#include <wx/menu.h>
#include <wx/radiobut.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/textentry.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/utils.h>
#include <wx/weakref.h>
#ifdef _WIN32
#include <wx/msw/wrapwin.h>
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iomanip>
#include <locale>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <typeinfo>
#include <vector>

namespace DSKY
{
namespace GuiTestHooks
{
namespace
{

// Clicks come this far apart in the cycles, so each step settles (its layout and paint) first
constexpr int STEP_MS = 150;

// PREFLIGHT_OPEN_OVERRIDES with an open delay of 0: the open waits for the command-line load
bool s_open_after_load = false;

// The variable's value, empty when it is not set
std::string env(const char *name)
{
    const char *value = std::getenv(name);
    return value != nullptr ? value : "";
}

// Runs `fn` once, `ms` from now, from a one-shot timer that is deleted after it fires
void after_ms(int ms, std::function<void()> fn)
{
    auto *timer = new wxTimer();
    timer->Bind(wxEVT_TIMER,
                [timer, fn = std::move(fn)](wxTimerEvent &)
                {
                    timer->Stop();
                    wxGetApp().CallAfter([timer]() { delete timer; });
                    fn();
                });
    timer->StartOnce(std::max(1, ms));
}

// "<row>,<ms>,<text>": the row in digits only (no sign, no space), stopping at `limit`, which is past every row; the
// delay after the first comma; the text everything after the second comma, which may be empty and may hold commas.
// False for fewer than two commas or a row that is not digits
bool parse_row_ms_text(const std::string &spec, size_t limit, size_t &row, int &ms, std::string &text)
{
    const size_t first = spec.find(',');
    if (first == std::string::npos || first == 0)
        return false;
    const size_t second = spec.find(',', first + 1);
    if (second == std::string::npos)
        return false;
    row = 0;
    for (size_t i = 0; i < first; ++i)
    {
        const char c = spec[i];
        if (c < '0' || c > '9')
            return false;
        row = std::min(row * 10 + size_t(c - '0'), limit);
    }
    ms = std::atoi(spec.c_str() + first + 1);
    text = spec.substr(second + 1);
    return true;
}

// Runs `fn` once the override panel's rows exist (at once when they do)
void when_prebuilt(std::function<void()> fn)
{
    if (wxGetApp().plater() != nullptr)
        wxGetApp().obj_settings()->on_prebuilt(std::move(fn));
}

// Closes the main frame the way a forced close does, whatever dialog is open
void close_frame()
{
    if (wxGetApp().mainframe != nullptr)
        wxGetApp().mainframe->Close(true);
}

// PREFLIGHT_CLOSE_WHEN: every 250 ms, whether <folder>/close-<own pid> exists. Once it does the timer stops and the
// main frame closes as the user's close does, the vetoable Close(false), so a save prompt still asks. The close runs
// from the event loop after the timer is deleted, so a prompt's modal loop never runs inside the timer's handler.
void start_close_when(const std::string &folder)
{
    const boost::filesystem::path trigger = boost::filesystem::path(folder) /
                                            ("close-" + std::to_string(static_cast<unsigned long>(wxGetProcessId())));
    auto *timer = new wxTimer();
    timer->Bind(wxEVT_TIMER,
                [timer, trigger](wxTimerEvent &)
                {
                    boost::system::error_code ec;
                    if (!boost::filesystem::exists(trigger, ec))
                        return;
                    timer->Stop();
                    wxGetApp().CallAfter(
                        [timer]()
                        {
                            delete timer;
                            if (wxGetApp().mainframe != nullptr)
                                wxGetApp().mainframe->Close(false);
                        });
                });
    timer->Start(250);
}

#ifdef _WIN32
// Ends the session as Windows does at a logoff: the query to every top-level window, then the end.
// Both are sent from this one event, so a dialog's modal loop is still on the stack when the end
// arrives (a critical shutdown that does not wait).
void end_session()
{
    std::vector<HWND> windows;
    for (wxWindow *window : wxTopLevelWindows)
        windows.push_back((HWND) window->GetHWND());
    bool may_end = true;
    for (HWND hwnd : windows)
        if (::IsWindow(hwnd) && !::SendMessage(hwnd, WM_QUERYENDSESSION, 0, ENDSESSION_LOGOFF))
            may_end = false;
    for (HWND hwnd : windows)
        if (::IsWindow(hwnd))
            ::SendMessage(hwnd, WM_ENDSESSION, may_end ? TRUE : FALSE, ENDSESSION_LOGOFF);
}
#endif

// The first object's X in the trace, in micrometres
void trace_first_object_x(const char *tag)
{
    const Model &model = wxGetApp().plater()->model();
    if (!model.objects.empty() && !model.objects.front()->instances.empty())
        GuiBudget::measure(tag, std::llround(model.objects.front()->instances.front()->get_offset().x() * 1000.));
}

// PREFLIGHT_MOVE_OBJECT_AT_MS: the first object moved 20 mm along X as a drag in the 3D view ends it
// (the selection translated, then GLCanvas3D::do_move with its undo snapshot)
void move_first_object()
{
    if (wxGetApp().plater() == nullptr || wxGetApp().plater()->model().objects.empty())
        return;
    GLCanvas3D *canvas = wxGetApp().plater()->canvas3D();
    Selection &selection = canvas->get_selection();
    trace_first_object_x("model.first_object_x.before_move");
    selection.add_object(0);
    selection.setup_cache();
    TransformationType trafo_type;
    trafo_type.set_relative();
    selection.translate(Vec3d(20., 0., 0.), trafo_type);
    canvas->do_move("Move Object");
    trace_first_object_x("model.first_object_x.after_move");
}

// PREFLIGHT_PASTE_MIRROR_AT_MS: round `round` of `rounds`. Every object but the first is removed, the first is
// copied and pasted as Ctrl+C and Ctrl+V do, the copy is mirrored along X as the toolbar does and the print is
// sliced; odd rounds also slice between the paste and the mirror. The next round starts `wait_ms` after the last slice.
// With `in_preview` the edits are made in the Preview, whose sidebar reslices after each of them. With `with_undo`
// the round then undoes the mirror and the paste and slices, redoes both and slices again.
void paste_mirror_round(int round, int rounds, int wait_ms, bool in_preview, bool with_undo)
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr || plater->model().objects.empty() || round >= rounds)
    {
        GuiBudget::measure("paste_mirror.done", round);
        after_ms(2000, close_frame);
        return;
    }
    if (!in_preview)
        plater->select_view_3D("3D");
    while (plater->model().objects.size() > 1)
        plater->remove(plater->model().objects.size() - 1);
    GuiBudget::measure("paste_mirror.round", round);
    Selection &selection = plater->canvas3D()->get_selection();
    selection.remove_all();
    selection.add_object(0);
    plater->copy_selection_to_clipboard();
    plater->paste_from_clipboard();
    const std::function<void()> next_round = [round, rounds, wait_ms, in_preview, with_undo]()
    {
        paste_mirror_round(round + 1, rounds, wait_ms, in_preview, with_undo);
    };
    // Undo (or redo) the mirror and the paste, then slice
    const auto step_history = [plater, in_preview](bool undo)
    {
        if (!in_preview)
            plater->select_view_3D("3D");
        for (int i = 0; i < 2; ++i)
            undo ? plater->undo() : plater->redo();
        GuiBudget::measure(undo ? "paste_mirror.undo" : "paste_mirror.redo", 2);
        plater->reslice();
    };
    const auto mirror_and_slice = [plater, wait_ms, in_preview, with_undo, next_round, step_history]()
    {
        if (!in_preview)
            plater->select_view_3D("3D");
        plater->mirror(X);
        plater->reslice();
        if (!with_undo)
        {
            after_ms(wait_ms, next_round);
            return;
        }
        after_ms(wait_ms,
                 [wait_ms, next_round, step_history]()
                 {
                     step_history(true);
                     after_ms(wait_ms,
                              [wait_ms, next_round, step_history]()
                              {
                                  step_history(false);
                                  after_ms(wait_ms, next_round);
                              });
                 });
    };
    if (round % 2 == 1)
    {
        plater->reslice();
        after_ms(wait_ms, mirror_and_slice);
    }
    else
        mirror_and_slice();
}

// PREFLIGHT_SELECT_OBJECTS_AT_MS: step `step` of the selection changes, then the next one later
void select_as_clicks(int step)
{
    if (wxGetApp().plater() == nullptr)
        return;
    ObjectList *list = wxGetApp().obj_list();
    Selection &selection = wxGetApp().plater()->canvas3D()->get_selection();
    switch (step)
    {
    case 0: // a click on the first object, as the list's selection event runs it
        if (list->GetModel()->IsEmpty())
            return;
        list->UnselectAll();
        list->Select(list->GetModel()->GetItemById(0));
        list->selection_changed();
        break;
    case 1:
        list->select_all();
        break;
    case 2:
        selection.remove_all();
        break;
    case 3:
        selection.add_object(0);
        break;
    default:
        return;
    }
    after_ms(STEP_MS, [step]() { select_as_clicks(step + 1); });
}

// Selects the first object and opens its override panel
void open_first_object_overrides()
{
    ObjectList *list = wxGetApp().plater() != nullptr ? wxGetApp().obj_list() : nullptr;
    if (list != nullptr && !list->GetModel()->IsEmpty())
        list->open_overrides(list->GetModel()->GetItemById(0));
}

// PREFLIGHT_CYCLE_OVERRIDES=<rounds>: the open override panel selects each of its categories in turn,
// then closes and opens again, `rounds` times; each switch and each open is traced
// (overrides.category.* and overrides.open.*)
void cycle_overrides(size_t step, size_t rounds)
{
    if (wxGetApp().plater() == nullptr)
        return;
    ObjectSettings *panel = wxGetApp().obj_settings();
    const size_t categories = size_t(std::max(0, panel->category_count()));
    if (categories == 0 || step >= (categories + 1) * rounds)
        return;
    // Each round: categories 1 .. n-1, back to the first, then a close and an open
    const size_t in_round = step % (categories + 1);
    if (in_round < categories)
        panel->select_category(int((in_round + 1) % categories));
    else
    {
        wxGetApp().obj_list()->close_overrides();
        open_first_object_overrides();
    }
    after_ms(STEP_MS, [step, rounds]() { cycle_overrides(step + 1, rounds); });
}

void cycle_overrides_from_env()
{
    const int rounds = std::atoi(env("PREFLIGHT_CYCLE_OVERRIDES").c_str());
    if (rounds > 0)
        wxGetApp().CallAfter([rounds]() { cycle_overrides(0, size_t(rounds)); });
}

// PREFLIGHT_CYCLE_EXTRUDERS=<rounds>: the Printer panel's Extruders section switches to every extruder
// in turn and back to the first, `rounds` times; each switch is traced (printer.extruder_switch.*).
// The override cycle follows, so their timings never overlap.
void cycle_printer_extruders(size_t next, size_t rounds)
{
    if (wxGetApp().plater() == nullptr)
        return;
    Sidebar &sidebar = wxGetApp().sidebar();
    const size_t count = sidebar.printer_extruders_count();
    if (count < 2 || next > count * rounds)
    {
        cycle_overrides_from_env();
        return;
    }
    sidebar.select_printer_extruder(next % count);
    after_ms(STEP_MS, [next, rounds]() { cycle_printer_extruders(next + 1, rounds); });
}

// The open, then the cycles one step later, so the open's layout and paint are not measured as the
// first step's
void open_then_cycle()
{
    open_first_object_overrides();
    after_ms(STEP_MS,
             []()
             {
                 const int rounds = std::atoi(env("PREFLIGHT_CYCLE_EXTRUDERS").c_str());
                 if (rounds > 0)
                     cycle_printer_extruders(1, size_t(rounds));
                 else
                     cycle_overrides_from_env();
             });
}

// PREFLIGHT_SELECT_PRINTER, as its combo switches it, then the open one step later, as a click would
// come: the timer fires once the switch's own layout and paint are done, so they are not measured as
// the open's. The open still waits for the panel's rows, so a build the switch started and never
// finished leaves the panel closed (the trace then has no open).
void switch_printer_then_open(const std::string &printer)
{
    if (!printer.empty())
        if (Tab *tab = wxGetApp().get_tab(Luminary::Preset::TYPE_PRINTER))
            tab->select_preset(printer);
    if (s_open_after_load)
        after_ms(STEP_MS, []() { when_prebuilt(open_then_cycle); });
}

// PREFLIGHT_RENDER_STEPS=<file> with PREFLIGHT_RENDER_OUT=<dir>: frames rendered under the settings each line of
// the file names, captured without the overlays as <dir>/<name>.png, with <dir>/<name>.txt holding what the
// frame rendered with (the render diagnostics) and, for bench=<frames>, the frame times of that many frames
// orbiting 0.2 degrees apart. One capture per line:
//     <name> [view=prepare|preview] [strip=shown|hidden] [lighting=basic|enhanced|full|auto]
//            [ssaa=off|1.5|2|4] [offscreen=0|1] [cam=iso|top|front|...] [fit=objects|bed]
//            [az=<degrees>] [zen=<degrees>] [zoom=<factor>] [ss=0|1] [pf=0|1] [aon=0|1] [bench=<frames>]
//            [bench_pass=1] [pfdump=1] [cull=0|1] [chunkcull=0|1] [occl=0|1] [occl_cap=<segments>]
//            [range=<lo>,<hi>] [probe=1] [hide=<names>] [slide=<n>]
//            [occl_shadow_all=<segments>|default] [occl_shadow_merge=0|1] [glrelease=1]
// bench_pass=1 with bench then renders as many frames again with the GPU finished at each pass boundary and writes
// bench_pass_frames, pass_<name>_ms (the median over those frames of each pass's time, 0 in a frame without it)
// and pass_sum_ms (the median of the per-frame sums); bench_median_ms stays the timed total of the first run.
// slide=<n>, after the capture (and the bench), moves the layer slider's upper thumb down one layer at a time n times
// (no lower than the lower thumb) and back up as many, each move through the slider as a drag makes it, then one frame
// finished on the GPU, and writes slide_steps (the moves made), slide_ms_avg and slide_ms_max (a step: the move with the
// host's follow-up and the frame), and per step on average its parts, which add up to it: slide_view_range_ms (the
// view ranges), slide_colors_ms with slide_colors_bytes_avg (the color buffer updates and the bytes they wrote),
// slide_lists_ms (the enabled lists, or the option list alone with its upload while the segment list is deferred),
// slide_chunks_ms (the chunk set of the segment list), slide_upload_ms with slide_upload_bytes_avg (the built lists'
// uploads), slide_filter_ms (the whole print's structure: its flags and the filter's application), wherever in the step
// the viewer did them;
// slide_moves_slider_ms (the host's moves slider update without that viewer work) and slide_frame_ms (the frame
// without it: the occlusion step and the draw); and slide_lists_deferred (the list updates over the run that deferred
// the segment list) and slide_occl_rounds_avg (the camera view's box test rounds per step).
// A line keeps the earlier lines' values for the keys it does not name (bench, bench_pass, pfdump, probe, slide and
// glrelease excepted); a key this list does not name is ignored.
// offscreen=1 renders through the offscreen target at scale 1, the path inset viewports took before the scene
// rendered into the window. ss=0|1 turns the toolpaths' per-sample shading on multisampled targets off or on (on until a line
// names it); <name>.txt records it as sample_shading, with sample_shading_active telling whether the captured
// frame's toolpath draw used it, sample_shading_gated whether the gate kept it off and sample_shading_reason why
// ("prefilter active", "pixel budget" or "sections resolvable"; empty when it was on or did not apply). pf=0|1 sets the app-config key toolpath_prefilter (the Performance preference "Smooth
// layer lines") and aon=0|1 the hidden key ao_toolpath_normals (the Full tier's SSAO normal of toolpath
// pixels rebuilt from depth); both stay as the config has them until a line names them, and <name>.txt
// records prefilter_requested, prefilter_active, prefilter_reason and ao_toolpath_normals (the depth step in
// G-buffer texels, 0 when off), and the prefilter's load-time neighbour search as pf_wall_vertices,
// pf_found_vertices (wall vertices that found the bead above), pf_excluded_segments (wall segments left out for a
// non-finite or out-of-range attribute), pf_unmatched_segments (wall segments that took a bead that does not
// continue their surface), pf_search_threads, pf_search_ms and pf_search_error (why the search failed,
// empty when it ran). pfdump=1 also writes <dir>/<name>_pf.csv with x,y,z,flags,offset_x,offset_y of every wall
// vertex (flags 1 wall, 2 found, 4 and 8 covered on the right and left, 16 unmatched; the offset in mm from the vertex
// to the bead above); with a pfdump line in the file the viewer keeps that per-vertex data after the load. cull=0|1 turns
// the toolpaths' sealed bead culling off or on
// (on until a line names it; set on the viewer, not in the config); <name>.txt records cull_enabled, cull_active
// (whether the captured frame's segment list was culled), cull_segments_drawn and cull_segments_total (the segments
// that list drew out of those enabled before culling), and the load-time pass as cull_ms, cull_resolution_mm,
// cull_threads and cull_error (why it failed, empty when it ran). chunkcull=0|1 turns the per-frame chunk culling
// (view frustum) off or on the same way; <name>.txt records chunkcull_enabled,
// chunkcull_active (whether the visible pass drew a chunk selection), chunks_total, chunks_drawn,
// chunk_segments_drawn and chunk_shadow_segments_drawn (the segments the visible and the shadow pass drew),
// chunk_build_ms (building the chunks of the segment list) and chunk_select_ms (the last camera selection). Every
// <name>.txt also records, since the load, list_upload_failures (the
// enabled list and chunk selection uploads whose buffer did not take the data: a GL error, or a buffer size other than
// the bytes handed over), list_upload_retries (the enabled list rebuilds made because of one, at most one per failed
// update) and list_upload_reason (why the last one failed, empty when none did; 0, 0 and empty by design), and the
// chunk structure of the whole print the load built (desktop OpenGL only; nothing is drawn from it yet): pc_valid,
// pc_chunks, pc_subcells, pc_segments, pc_bytes and pc_build_ms, and of the last enabled list update pc_filter_ms
// (flagging the sub-cells that can hold an enabled segment, with the filter's application when one ran) and
// pc_candidate_subcells (the sub-cells flagged), and of the last application of the filter to the structure
// (occlusion culling on) pc_apply_ms and
// pc_applied_subcells (the sub-cells partitioned again). occl=0|1 turns occlusion culling off or on the same way (on,
// as the application has it, until a line names it): each camera pass and the shadow pass draws the sub-cells of that
// structure whose boxes pass against the depth of what was drawn for its view. occl_cap=<segments> sets the most
// segments of a view's last draw set (nearest first) a step draws as its first occluders (0, no cap, until a line
// names it). occl_shadow_all=<segments> sets the most enabled segments the shadow view draws whole, with no step (0
// never; the viewer's built-in limit until a line names it, and again for occl_shadow_all=default).
// occl_shadow_merge=0|1 turns off or on the shadow pass's merge after a step: the step's occluder depth written into
// the shadow map and only the residual drawn in place of the draw set (on until a line names it). Outside a
// capture, PREFLIGHT_OCCLUSION=0 turns occlusion culling off and
// PREFLIGHT_OCCLUSION_CAP=<segments> sets the cap when the
// G-code viewer initializes (GCodeViewer::init); a capture's lines set both from their own keys. Every <name>.txt
// records occl_enabled, occl_cap, occl_shadow_all_max (the shadow view's limit in effect), of the camera view's last
// pass occl_active, occl_reason (why it did not apply, empty when it did), occl_rounds (box tests run), occl_points
// (boxes tested: chunks, then sub-cells of the chunks that passed, over the rounds), occl_visible_subcells,
// occl_occluder_segments (drawn as occluders, over the rounds), occl_segments_drawn (the draw set) and occl_ms (the
// step's time, 0 when the pass took the result of an unchanged view, whose other figures are those of the step that
// made it), of the shadow view's occl_shadow_active, occl_shadow_all (1 when it drew the whole enabled set with no
// step), occl_shadow_reason, occl_shadow_rounds, occl_shadow_segments_drawn, occl_shadow_ms, occl_shadow_merge (the
// switch), occl_shadow_merged (1 when the last shadow pass merged its step's depth and drew only the residual) and
// occl_shadow_residual_segments (the residual its step wrote, 0 for a stored or whole-set result), and since the load
// occl_steps and occl_cached (steps run, passes that took a step's stored result; a whole enabled set is in neither),
// occl_map_fallbacks and occl_map_fallback_reason (lists written through a copy because their buffer could not be
// mapped, and why the last one was: map failed or unmap failed; 0 and empty by design), occl_shadow_merge_fallbacks
// and occl_shadow_merge_reason (shadow passes whose step could not merge and drew the whole draw set, and why the
// last one could not; 0 and empty by design without an occluder cap). A bench line also records the
// step over its bench frames: occl_bench_steps and occl_bench_cached (the camera view's steps run and stored results
// taken), per step occl_bench_rounds_avg, occl_bench_points_avg, occl_bench_segments_avg (the draw set),
// occl_bench_occluders_avg (segments drawn as occluders, every round), occl_bench_visible_avg (sub-cells that passed),
// occl_bench_new_segments_avg (the enabled segments of the sub-cells that passed the first test and were not
// predicted) and occl_bench_ms_avg, and per step by part occl_bench_emit_ms (choosing, writing and uploading
// occluders), occl_bench_depth_ms (drawing them), occl_bench_pyramid_ms, occl_bench_test_ms (the box test draws),
// occl_bench_readback_ms (the readbacks, which wait for the GPU) and occl_bench_list_ms (ordering, writing and
// uploading the draw set); the draw parts time the GL calls, the readback the GPU's work before it. Then
// occl_bench_shadow_steps, occl_bench_shadow_ms_avg, occl_bench_shadow_all (its passes that drew the whole enabled
// set, written or kept), occl_bench_shadow_merged (its passes that merged their step's depth) and
// occl_bench_shadow_residual_avg (the residual's segments per merged pass) for the shadow view.
// range=<lo>,<hi> moves the Preview's layer slider
// to those fractions of the layer count (0,1 the full range until a line names it); <name>.txt records the viewer's
// displayed layers as layers_range=<first>,<last> and layers_count. moves=<lo>,<hi> then sets the Preview's moves slider
// (the position within the top layer) to those fractions of its span, as a drag sets it, on every line after the layer
// range and before the feature types (0,1 the full span until a line names it; a value that is not two numbers from 0
// to 1 ends the run with <dir>/_error.txt); <name>.txt records the slider's thumbs and last position as
// moves_range=<lo>,<hi>,<max>. hide=<names> hides the feature types it names,
// comma separated, and shows every other one, each toggled as a click on its legend row toggles it (none hidden until
// a line names it; hide= or hide=none shows them all). The names are the extrusion roles in lower case with
// underscores: serpentine, serpentine_overhang, perimeter, external_perimeter, overhang_perimeter,
// interlocking_perimeter, internal_infill, solid_infill, top_solid_infill, ironing, bridge_infill, gap_fill, skirt,
// support_material, support_material_interface, wipe_tower, custom; any other name ends the run with
// <dir>/_error.txt. <name>.txt records the roles the viewer has hidden as hidden_roles, comma separated, empty when
// none. probe=1 compares the line's captured frame with what its camera sees: the camera's view of the whole chunk
// order (the enabled list; chunkcull=0 leaves none, and the probe does not run) rendered as segment ids at the size of
// the viewport the toolpaths drew to, so each pixel has its segment and sub-cell. <name>.txt then records probe_ran,
// probe_error (why it did not run), probe_width and probe_height, probe_list_segments (the enabled list),
// probe_drawn_segments (the segments the frame drew), probe_visible_segments (the segments that own a pixel of that
// view), probe_view_segments (the segments of the sub-cells that own a pixel), probe_view_chunks and
// probe_view_chunk_segments (the chunks that hold such a sub-cell, and their segments), probe_view_subcells and
// probe_view_pixels (the sub-cells that own a pixel, and the view's toolpath pixels), probe_chunk_culled_subcells and
// probe_chunk_culled_pixels (of them, those the frustum selection drops; none when the frame drew no selection) and
// probe_ms. Every probe also runs the occlusion box test against that view's own depth, through its farthest-depth
// pyramid: probe_box_chunks_tested, probe_box_chunks_visible and
// probe_box_chunks_outside (the chunk boxes tested, those that pass, those off the view or beyond the far plane; the
// rest are occluded), probe_box_chunk_segments (the segments of the chunks that pass), probe_box_subcells_tested (the
// sub-cells of those chunks), probe_box_subcells_visible and probe_box_segments (of them, those whose own box passes,
// and their segments: the draw set), probe_box_exact_subcells_visible and probe_box_exact_segments (the same tested
// against the full-resolution depth in place of the pyramid), probe_box_misses (sub-cells that own a pixel and are not
// in the draw set) and probe_box_ms (the box test's time, which probe_ms leaves out). Then its faces variant, which
// bounds a box's depth per pyramid texel by its front faces' planes, read where its rectangle covers at most 4 or 8
// texels per axis: probe_box4_subcells_visible, probe_box4_segments and probe_box4_misses (of the sub-cells tested
// above, those that pass with 4 texels, their segments, and those that own a pixel and do not pass),
// probe_box8_subcells_visible, probe_box8_segments and probe_box8_misses (the same with 8), probe_box4_chunks_visible,
// probe_box4_chunk_segments and probe_box4_chunk_misses (every chunk box with 4 texels: those that pass, their
// segments, and the sub-cells that own a pixel in a chunk that does not) and probe_box_faces_ms (the faces variant's
// time). Then the faces test on the chunk structure of the whole print with its tight boxes, under the frame's
// settings: probe_pc_chunks_tested and probe_pc_chunks_visible (4 texels on every chunk that holds a flagged
// sub-cell), probe_pc_subcells_tested and probe_pc_subcells_visible (8 texels on the flagged sub-cells of the chunks
// that pass), probe_pc_segments (the enabled segments of the sub-cells that pass: what that design would draw),
// probe_pc_misses (its sub-cells that own a pixel and do not pass: their chunk or their own box failed, or their flag
// is 0), probe_pc_enabled_segments (the enabled segments of every sub-cell, cull_segments_total for a structure that
// matches the list) and probe_pc_ms (that part's time). Then the segment test, each enabled segment of the sub-cells
// that pass tested on its own (its two ends' balls, 8 texels per axis): probe_seg_tested (the segments tested,
// probe_pc_segments), probe_seg_visible (those that pass: what a third level would draw), probe_seg_misses (the
// segments that own a pixel and do not pass: their sub-cell failed or their own test did; 0 by design),
// probe_seg_owners (the segments that own a pixel, probe_visible_segments) and probe_seg_ms (that part's time, which
// probe_pc_ms leaves out). With occl=1 and the frame drawn from the occlusion draw set
// (probe_occl 1), probe_occl_drawn_segments (its segments), probe_occl_missing_subcells, probe_occl_missing_pixels and
// probe_occl_missing_segments (the structure's sub-cells that own a pixel of the view and are not in the camera
// view's draw set, those pixels and the segments of them that own one: 0 by design; probe_occl_error says why they
// were not counted), and the cross-check of the GPU box test against the CPU rule on the culler's depth of one round
// from that draw set: probe_occl_xcheck_chunks and probe_occl_xcheck_subcells (compared),
// probe_occl_xcheck_chunk_gpu_only and probe_occl_xcheck_gpu_only (passed on the GPU alone, harmless),
// probe_occl_xcheck_chunk_cpu_only and probe_occl_xcheck_cpu_only (passed on the CPU alone, unsafe, expected 0) and
// probe_occl_xcheck_error (why it did not run). When the frame's Full lighting shadow pass runs, it checks the shadow
// map it drew against the light's view of the whole enabled list drawn by its program into a depth target of its own:
// probe_shadow_ran and probe_shadow_error (why it did not run; both unset when the frame had no shadow pass),
// probe_shadow_texels (the texels a bead covers), probe_shadow_missing_texels (those where the bead lies nearer than
// the map, missing from it: 0 by design) with probe_shadow_max_gap (the largest such gap in window depth),
// probe_shadow_segments_drawn (the segments the shadow pass drew), probe_shadow_list_segments (the enabled list's) and
// probe_shadow_ms. <dir>/<name>_probe.png shows the camera's view: black no toolpath, grey drawn, blue dropped by the
// chunk selection or left out of the occlusion draw set. glrelease=1 releases the GL context just before the line's
// keys are applied, so the state change the line makes (the feature types, the layer range) runs with no context
// current, as it does after the window lost focus; the settling frames and the capture then run as usual. Every
// <name>.txt records the last G-code load's phases in wall milliseconds: load_convert_ms, load_viewer_cpu_ms (the
// viewer's preparation outside its uploads, its sealed bead pass, its neighbour search, the chunk build of its list
// and the build of the whole print's chunk structure, pc_build_ms), load_gl_upload_ms with load_gl_upload_bytes,
// load_cog_ms, load_bounds_ms (with the bed check),
// load_gcode_window_ms, load_total_ms (with a preparation on the slicing thread, its time and the UI thread's part)
// and load_vertices; where the preparation ran as load_prepare_thread (slicing or ui) with load_prepare_fallback (why
// not on the slicing thread, empty when it was), the UI thread's part as load_install_ms, the Preview's work after the
// load as load_post_ms, the first frame drawing the toolpaths as load_first_frame_ms, and ui_max_stall_ms, the longest
// time the UI thread stayed away from its event loop from the start of the slice to that frame. The Preview is sliced
// once, before the first line that shows it; the frame closes after the last capture, leaving <dir>/_done.txt, or
// earlier with <dir>/_error.txt holding the reason when the slice leaves no toolpaths, a line's hide names an unknown
// feature type or a line's moves value is not two fractions.
struct RenderStep
{
    std::string name;
    std::map<std::string, std::string> keys;
};
std::vector<RenderStep> s_render_steps;
std::map<std::string, std::string> s_render_state;
std::string s_render_out;
// The viewer's built-in occl_shadow_all limit, read before the first line sets it
std::optional<size_t> s_occl_shadow_all_default;

constexpr double DEGREES = 3.14159265358979323846 / 180.0;

std::vector<RenderStep> read_render_steps(const std::string &path)
{
    std::vector<RenderStep> steps;
    boost::nowide::ifstream in(path);
    for (std::string line; std::getline(in, line);)
    {
        if (const size_t hash = line.find('#'); hash != std::string::npos)
            line.erase(hash);
        std::istringstream words(line);
        RenderStep step;
        if (!(words >> step.name))
            continue;
        for (std::string word; words >> word;)
            if (const size_t eq = word.find('='); eq != std::string::npos)
                step.keys[word.substr(0, eq)] = word.substr(eq + 1);
        steps.push_back(std::move(step));
    }
    return steps;
}

std::string render_value(const std::string &key, const std::string &fallback)
{
    auto it = s_render_state.find(key);
    return it != s_render_state.end() ? it->second : fallback;
}

// The feature type names of the hide key, one per extrusion role but None, in the roles' order
struct RoleName
{
    const char *name;
    libvgcode::EGCodeExtrusionRole role;
};
constexpr RoleName ROLE_NAMES[] = {
    {"serpentine", libvgcode::EGCodeExtrusionRole::Serpentine},
    {"serpentine_overhang", libvgcode::EGCodeExtrusionRole::SerpentineOverhang},
    {"perimeter", libvgcode::EGCodeExtrusionRole::Perimeter},
    {"external_perimeter", libvgcode::EGCodeExtrusionRole::ExternalPerimeter},
    {"overhang_perimeter", libvgcode::EGCodeExtrusionRole::OverhangPerimeter},
    {"interlocking_perimeter", libvgcode::EGCodeExtrusionRole::InterlockingPerimeter},
    {"internal_infill", libvgcode::EGCodeExtrusionRole::InternalInfill},
    {"solid_infill", libvgcode::EGCodeExtrusionRole::SolidInfill},
    {"top_solid_infill", libvgcode::EGCodeExtrusionRole::TopSolidInfill},
    {"ironing", libvgcode::EGCodeExtrusionRole::Ironing},
    {"bridge_infill", libvgcode::EGCodeExtrusionRole::BridgeInfill},
    {"gap_fill", libvgcode::EGCodeExtrusionRole::GapFill},
    {"skirt", libvgcode::EGCodeExtrusionRole::Skirt},
    {"support_material", libvgcode::EGCodeExtrusionRole::SupportMaterial},
    {"support_material_interface", libvgcode::EGCodeExtrusionRole::SupportMaterialInterface},
    {"wipe_tower", libvgcode::EGCodeExtrusionRole::WipeTower},
    {"custom", libvgcode::EGCodeExtrusionRole::Custom},
};
static_assert(std::size(ROLE_NAMES) + 1 == libvgcode::GCODE_EXTRUSION_ROLES_COUNT, "a name for every role but None");

// The roles a hide value names, comma separated ("" or "none": none); false, with the name in `unknown`, at the first
// name that is not a feature type
bool parse_hidden_roles(const std::string &value, std::set<libvgcode::EGCodeExtrusionRole> &roles, std::string &unknown)
{
    roles.clear();
    if (value == "none")
        return true;
    std::istringstream names(value);
    for (std::string name; std::getline(names, name, ',');)
    {
        if (name.empty())
            continue;
        const auto it = std::find_if(std::begin(ROLE_NAMES), std::end(ROLE_NAMES),
                                     [&name](const RoleName &entry) { return name == entry.name; });
        if (it == std::end(ROLE_NAMES))
        {
            unknown = name;
            return false;
        }
        roles.insert(it->role);
    }
    return true;
}

GLCanvas3D *render_canvas()
{
    return wxGetApp().plater() != nullptr ? wxGetApp().plater()->get_current_canvas3D() : nullptr;
}

// The layer slider's thumb positions the range key names for a print of `layers` layers: slider position p shows
// toolpath layers up to p - 1; false without layers
bool range_slider_positions(size_t layers, int &lo_pos, int &hi_pos)
{
    if (layers == 0)
        return false;
    const std::string range = render_value("range", "0,1");
    const size_t comma = range.find(',');
    double lo = std::clamp(std::atof(range.substr(0, comma).c_str()), 0.0, 1.0);
    double hi = comma != std::string::npos ? std::clamp(std::atof(range.substr(comma + 1).c_str()), 0.0, 1.0) : 1.0;
    if (lo > hi)
        std::swap(lo, hi);
    const double last = double(layers - 1);
    lo_pos = 1 + int(std::lround(lo * last));
    hi_pos = 1 + int(std::lround(hi * last));
    return true;
}

// The fractions of the moves slider's span a moves value names, lower first; false unless it is two numbers from 0 to
// 1 separated by a comma
bool parse_moves_fractions(const std::string &value, double &lo, double &hi)
{
    const size_t comma = value.find(',');
    if (comma == std::string::npos)
        return false;
    const auto fraction = [](const std::string &text, double &out)
    {
        std::istringstream in(text);
        in.imbue(std::locale::classic());
        return !text.empty() && (in >> out) && (in >> std::ws).eof() && out >= 0.0 && out <= 1.0;
    };
    if (!fraction(value.substr(0, comma), lo) || !fraction(value.substr(comma + 1), hi))
        return false;
    if (lo > hi)
        std::swap(lo, hi);
    return true;
}

// The Preview that owns the canvas; null for the Prepare view's canvas
Preview *render_preview(GLCanvas3D &canvas)
{
    return dynamic_cast<Preview *>(canvas.get_wxglcanvas_parent());
}

void write_text(const std::string &path, const std::string &text)
{
    boost::nowide::ofstream out(path);
    out << text;
}

// Every wall vertex of the loaded toolpaths with its prefilter neighbour data, in the C locale so the decimal
// separator is always a point
void write_prefilter_csv(const std::string &path, const GCodeViewer &viewer)
{
    const std::vector<float> &offset_x = viewer.get_prefilter_offsets_x();
    const std::vector<float> &offset_y = viewer.get_prefilter_offsets_y();
    const std::vector<uint8_t> &flags = viewer.get_prefilter_flags();
    const size_t count = std::min({flags.size(), offset_x.size(), offset_y.size()});
    boost::nowide::ofstream out(path);
    out.imbue(std::locale::classic());
    out << std::fixed << std::setprecision(5) << "x,y,z,flags,offset_x,offset_y\n";
    for (size_t i = 0; i < count; ++i)
    {
        if ((flags[i] & 1) == 0)
            continue;
        const libvgcode::Vec3 &position = viewer.get_gcode_vertex_at(i).position;
        out << position[0] << ',' << position[1] << ',' << position[2] << ',' << int(flags[i]) << ',' << offset_x[i]
            << ',' << offset_y[i] << '\n';
    }
}

// The visibility probe's class of each pixel as an image: no toolpath black, drawn by the pass grey, dropped by the
// chunk selection or left out of the occlusion draw set blue. Nothing is written for a mask that does not hold width x
// height classes.
void write_probe_png(const std::string &path, const std::vector<uint8_t> &mask, int width, int height)
{
    if (width <= 0 || height <= 0 || mask.size() != size_t(width) * size_t(height))
        return;
    static constexpr uint8_t colours[3][3] = {{0, 0, 0}, {128, 128, 128}, {60, 120, 255}};
    std::vector<uint8_t> rgb(mask.size() * 3);
    const size_t row = size_t(width);
    for (int y = 0; y < height; ++y)
    {
        // GL rows run bottom up, PNG rows top down
        const uint8_t *src = mask.data() + size_t(height - 1 - y) * row;
        uint8_t *dst = rgb.data() + size_t(y) * row * 3;
        for (size_t x = 0; x < row; ++x)
            std::copy_n(colours[std::min<uint8_t>(src[x], 2)], 3, dst + x * 3);
    }
    Luminary::png::write_rgb_to_file(path, size_t(width), size_t(height), rgb.data());
}

// The view, the strip, the render preferences, the layer range, the moves slider (the fractions parsed from the moves
// key), the hidden feature types (parsed from the hide key) and the camera the accumulated keys name
void apply_render_state(const std::set<libvgcode::EGCodeExtrusionRole> &hidden_roles, double moves_lo, double moves_hi)
{
    Plater *plater = wxGetApp().plater();
    AppConfig *config = wxGetApp().app_config;
    const bool preview = render_value("view", "prepare") == "preview";
    plater->select_view_3D(preview ? "Preview" : "3D");
    GLCanvas3D *canvas = render_canvas();
    if (canvas == nullptr)
        return;
    const bool strip_hidden = render_value("strip", "shown") == "hidden";
    if (preview)
    {
        // The Preview's strip is free while the legend, not the sidebar, owns it and the legend is off
        config->set("preview_sidebar", "0");
        canvas->show_legend(!strip_hidden);
    }
    else if (wxGetApp().sidebar().is_collapsed != strip_hidden)
        plater->collapse_sidebar(strip_hidden);
    config->set("canvas_lighting_quality", render_value("lighting", config->get("canvas_lighting_quality")));
    wxGetApp().request_phong_shaders();
    config->set("canvas_ssaa_scale", render_value("ssaa", config->get("canvas_ssaa_scale")));
    // The toolpath prefilter and SSAO toolpath normal keys stay as the config has them until a line names them
    if (const std::string pf = render_value("pf", ""); !pf.empty())
        config->set("toolpath_prefilter", pf);
    if (const std::string aon = render_value("aon", ""); !aon.empty())
        config->set("ao_toolpath_normals", aon);
    SceneSupersampler::s_test_force_offscreen = render_value("offscreen", "0") == "1";
    canvas->get_gcode_viewer().set_sample_shading(render_value("ss", "1") != "0");
    canvas->get_gcode_viewer().set_sealed_bead_culling(render_value("cull", "1") != "0");
    canvas->get_gcode_viewer().set_chunk_culling(render_value("chunkcull", "1") != "0");
    canvas->get_gcode_viewer().set_occlusion_culling(render_value("occl", "1") != "0");
    canvas->get_gcode_viewer().set_occlusion_occluder_cap(
        size_t(std::strtoull(render_value("occl_cap", "0").c_str(), nullptr, 10)));
    // The shadow view's whole-set limit: the viewer's built-in one until a line names it, and for "default"
    if (!s_occl_shadow_all_default)
        s_occl_shadow_all_default = canvas->get_gcode_viewer().get_occlusion_shadow_all_max();
    const std::string shadow_all = render_value("occl_shadow_all", "default");
    canvas->get_gcode_viewer().set_occlusion_shadow_all_max(
        shadow_all == "default" ? *s_occl_shadow_all_default : size_t(std::strtoull(shadow_all.c_str(), nullptr, 10)));
    canvas->get_gcode_viewer().set_occlusion_shadow_merge(render_value("occl_shadow_merge", "1") != "0");
    if (preview && canvas->get_gcode_viewer().has_data())
    {
        // The layer range moves the layer slider's thumbs, as a drag does. The Preview's setter puts its second
        // argument on the lower thumb and its first on the higher.
        int lo_pos = 0;
        int hi_pos = 0;
        if (range_slider_positions(canvas->get_gcode_viewer().get_layers_zs().size(), lo_pos, hi_pos))
            plater->set_preview_layers_slider_values_range(hi_pos, lo_pos);
        // The moves slider's thumbs, as a drag sets them. Every layer range update resets the moves slider to its full
        // span, so each line sets them again after the range; a drag that leaves them in place moves nothing.
        if (Preview *host = render_preview(*canvas))
        {
            int lower = 0;
            int higher = 0;
            int min_pos = 0;
            int max_pos = 0;
            host->test_moves_slider_positions(lower, higher, min_pos, max_pos);
            const double span = double(max_pos - min_pos);
            const int target_lower = min_pos + int(std::lround(moves_lo * span));
            const int target_higher = min_pos + int(std::lround(moves_hi * span));
            if (target_lower != lower || target_higher != higher)
                host->test_set_moves_slider_span(target_lower, target_higher);
        }
        // The feature types toggle as the legend toggles them, after the sliders as a user moves a slider and then
        // clicks the legend; the enabled list is rebuilt by the next render
        canvas->get_gcode_viewer().test_set_hidden_extrusion_roles(hidden_roles);
    }

    canvas->select_view(render_value("cam", "iso"));
    if (render_value("fit", "objects") == "bed")
        canvas->zoom_to_bed();
    else if (preview)
        canvas->zoom_to_gcode();
    else
        canvas->zoom_to_volumes();
    Camera &camera = canvas->get_camera();
    camera.rotate_on_sphere(std::atof(render_value("az", "0").c_str()) * DEGREES,
                            std::atof(render_value("zen", "0").c_str()) * DEGREES, false);
    const double zoom = std::atof(render_value("zoom", "1").c_str());
    if (zoom > 0.0)
        camera.set_zoom(camera.get_zoom() * zoom);
    canvas->set_as_dirty();
}

// slide=<n>: the layer slider's upper thumb moved down one layer at a time n times (no lower than the lower thumb), then
// back up as many times, each move made through the slider as a drag makes it and followed by one frame finished on
// the GPU. The steps' times as sidecar lines: the whole step on average and at its worst, and per step on average its
// parts, which add up to it: the viewer's view ranges, colors, lists, list chunk set, list uploads and structure
// filter, wherever they ran; the host's moves slider update without them; the frame without them.
std::string slide_layers(GLCanvas3D &canvas, int count)
{
    Plater *plater = wxGetApp().plater();
    GCodeViewer &viewer = canvas.get_gcode_viewer();
    std::vector<int> positions;
    int lo_pos = 0;
    int hi_pos = 0;
    if (count > 0 && viewer.has_data() && range_slider_positions(viewer.get_layers_zs().size(), lo_pos, hi_pos))
    {
        const int steps = std::min(count, hi_pos - lo_pos);
        for (int i = 1; i <= steps; ++i)
            positions.push_back(hi_pos - i);
        for (int i = steps - 1; i >= 0; --i)
            positions.push_back(hi_pos - i);
    }
    using Clock = std::chrono::steady_clock;
    const auto ms = [](Clock::time_point from, Clock::time_point to)
    {
        return std::chrono::duration<double, std::milli>(to - from).count();
    };
    double step_ms = 0.0;
    double step_max_ms = 0.0;
    double frame_ms = 0.0;
    double moves_slider_ms = 0.0;
    double rounds = 0.0;
    libvgcode::ViewUpdateStats parts;
    for (const int position : positions)
    {
        viewer.reset_view_update_stats();
        viewer.reset_layers_range_times();
        viewer.reset_occlusion_bench();
        const Clock::time_point start = Clock::now();
        plater->set_preview_layers_slider_values_range(position, lo_pos);
        const Clock::time_point moved = Clock::now();
        const double moved_viewer_ms = viewer.get_view_update_stats().total_ms();
        canvas.set_as_dirty();
        canvas.render();
        canvas.test_finish_gl();
        const Clock::time_point end = Clock::now();
        const libvgcode::ViewUpdateStats &stats = viewer.get_view_update_stats();
        const double step = ms(start, end);
        step_ms += step;
        step_max_ms = std::max(step_max_ms, step);
        frame_ms += ms(moved, end) - (stats.total_ms() - moved_viewer_ms);
        moves_slider_ms += viewer.get_layers_range_times().moves_slider_ms;
        rounds += double(viewer.get_occlusion_stats().camera_bench.rounds);
        parts.view_range_ms += stats.view_range_ms;
        parts.colors_ms += stats.colors_ms;
        parts.colors_bytes += stats.colors_bytes;
        parts.lists_ms += stats.lists_ms;
        parts.lists_deferred += stats.lists_deferred;
        parts.chunks_ms += stats.chunks_ms;
        parts.upload_ms += stats.upload_ms;
        parts.upload_bytes += stats.upload_bytes;
        parts.filter_ms += stats.filter_ms;
    }
    const double steps = positions.empty() ? 1.0 : double(positions.size());
    std::ostringstream out;
    out << "slide_steps=" << positions.size() << "\nslide_ms_avg=" << step_ms / steps
        << "\nslide_ms_max=" << step_max_ms << "\nslide_view_range_ms=" << parts.view_range_ms / steps
        << "\nslide_colors_ms=" << parts.colors_ms / steps
        << "\nslide_colors_bytes_avg=" << double(parts.colors_bytes) / steps
        << "\nslide_moves_slider_ms=" << moves_slider_ms / steps << "\nslide_lists_ms=" << parts.lists_ms / steps
        << "\nslide_lists_deferred=" << parts.lists_deferred << "\nslide_chunks_ms=" << parts.chunks_ms / steps
        << "\nslide_upload_ms=" << parts.upload_ms / steps
        << "\nslide_upload_bytes_avg=" << double(parts.upload_bytes) / steps
        << "\nslide_filter_ms=" << parts.filter_ms / steps << "\nslide_frame_ms=" << frame_ms / steps
        << "\nslide_occl_rounds_avg=" << rounds / steps << "\n";
    return out.str();
}

void run_render_step(size_t index);

void capture_render_step(size_t index)
{
    GLCanvas3D *canvas = render_canvas();
    if (canvas == nullptr)
        return;
    const RenderStep &step = s_render_steps[index];
    const std::string base = s_render_out + "/" + step.name;
    // A probe line probes the captured frame
    const auto probe_key = step.keys.find("probe");
    const bool probe = probe_key != step.keys.end() && probe_key->second == "1";
    canvas->test_capture_scene(
        [base](const std::vector<uint8_t> &rgb, int width, int height)
        {
            // GL rows run bottom up, PNG rows top down
            std::vector<uint8_t> top_down(rgb.size());
            const size_t row = size_t(width) * 3;
            for (int y = 0; y < height; ++y)
                std::copy_n(rgb.data() + size_t(height - 1 - y) * row, row, top_down.data() + size_t(y) * row);
            Luminary::png::write_rgb_to_file(base + ".png", size_t(width), size_t(height), top_down.data());
        });
    canvas->set_as_dirty();
    if (probe)
        canvas->get_gcode_viewer().request_visibility_probe();
    canvas->render();
    std::string text = RenderDiagnostics::to_key_values(canvas->get_frame_info()) + RenderDiagnostics::counters_text();
    {
        std::ostringstream toolpaths;
        const GCodeViewer &gcode_viewer = canvas->get_gcode_viewer();
        toolpaths << "sample_shading=" << (gcode_viewer.get_sample_shading() ? 1 : 0)
                  << "\nsample_shading_active=" << (gcode_viewer.is_sample_shading_active() ? 1 : 0)
                  << "\nsample_shading_gated=" << (gcode_viewer.is_sample_shading_gated() ? 1 : 0)
                  << "\nsample_shading_reason=" << gcode_viewer.get_sample_shading_reason() << "\n";
        const libvgcode::PrefilterNeighbourStats &neighbours = gcode_viewer.get_prefilter_neighbour_stats();
        toolpaths << "pf_wall_vertices=" << neighbours.wall_vertices
                  << "\npf_found_vertices=" << neighbours.found_vertices
                  << "\npf_excluded_segments=" << neighbours.excluded_segments
                  << "\npf_unmatched_segments=" << neighbours.unmatched_segments
                  << "\npf_search_threads=" << neighbours.search_threads << "\npf_search_ms=" << neighbours.search_ms
                  << "\npf_search_error=" << neighbours.error << "\n";
        const libvgcode::SealedBeadStats &sealed = gcode_viewer.get_sealed_bead_stats();
        toolpaths << "cull_enabled=" << (gcode_viewer.get_sealed_bead_culling() ? 1 : 0)
                  << "\ncull_active=" << (sealed.active ? 1 : 0) << "\ncull_segments_drawn=" << sealed.segments_drawn
                  << "\ncull_segments_total=" << sealed.segments_total << "\ncull_ms=" << sealed.ms
                  << "\ncull_resolution_mm=" << sealed.resolution_mm << "\ncull_threads=" << sealed.threads
                  << "\ncull_error=" << sealed.error << "\n";
        const libvgcode::ViewChunkStats &chunks = gcode_viewer.get_view_chunk_stats();
        toolpaths << "chunkcull_enabled=" << (gcode_viewer.get_chunk_culling() ? 1 : 0)
                  << "\nchunkcull_active=" << (chunks.active ? 1 : 0) << "\nchunks_total=" << chunks.chunks_total
                  << "\nchunks_drawn=" << chunks.chunks_drawn << "\nchunk_segments_drawn=" << chunks.segments_drawn
                  << "\nchunk_shadow_segments_drawn=" << chunks.shadow_segments_drawn
                  << "\nchunk_build_ms=" << chunks.build_ms << "\nchunk_select_ms=" << chunks.select_ms << "\n";
        const libvgcode::ListUploadStats &list_uploads = gcode_viewer.get_list_upload_stats();
        toolpaths << "list_upload_failures=" << list_uploads.failures
                  << "\nlist_upload_retries=" << list_uploads.retries << "\nlist_upload_reason=" << list_uploads.reason
                  << "\n";
        const libvgcode::PrintChunkStats &print_chunks = gcode_viewer.get_print_chunk_stats();
        toolpaths << "pc_valid=" << (print_chunks.valid ? 1 : 0) << "\npc_chunks=" << print_chunks.chunks
                  << "\npc_subcells=" << print_chunks.subcells << "\npc_segments=" << print_chunks.segments
                  << "\npc_bytes=" << print_chunks.bytes << "\npc_build_ms=" << print_chunks.build_ms
                  << "\npc_filter_ms=" << print_chunks.filter_ms
                  << "\npc_candidate_subcells=" << print_chunks.candidate_subcells
                  << "\npc_apply_ms=" << print_chunks.apply_ms
                  << "\npc_applied_subcells=" << print_chunks.applied_subcells << "\n";
        const libvgcode::OcclusionStats &occl = gcode_viewer.get_occlusion_stats();
        toolpaths << "occl_enabled=" << (gcode_viewer.get_occlusion_culling() ? 1 : 0)
                  << "\noccl_cap=" << gcode_viewer.get_occlusion_occluder_cap()
                  << "\noccl_shadow_all_max=" << gcode_viewer.get_occlusion_shadow_all_max()
                  << "\noccl_active=" << (occl.camera.active ? 1 : 0) << "\noccl_reason=" << occl.camera.reason
                  << "\noccl_rounds=" << occl.camera.rounds
                  << "\noccl_points=" << occl.camera.chunks_tested + occl.camera.subcells_tested
                  << "\noccl_visible_subcells=" << occl.camera.subcells_visible
                  << "\noccl_occluder_segments=" << occl.camera.occluder_segments
                  << "\noccl_segments_drawn=" << occl.camera.segments_drawn << "\noccl_ms=" << occl.camera.ms
                  << "\noccl_shadow_active=" << (occl.shadow.active ? 1 : 0)
                  << "\noccl_shadow_all=" << (occl.shadow.all ? 1 : 0) << "\noccl_shadow_reason=" << occl.shadow.reason
                  << "\noccl_shadow_rounds=" << occl.shadow.rounds
                  << "\noccl_shadow_segments_drawn=" << occl.shadow.segments_drawn
                  << "\noccl_shadow_ms=" << occl.shadow.ms
                  << "\noccl_shadow_merge=" << (gcode_viewer.get_occlusion_shadow_merge() ? 1 : 0)
                  << "\noccl_shadow_merged=" << (occl.shadow.merged ? 1 : 0)
                  << "\noccl_shadow_residual_segments=" << occl.shadow.residual_segments
                  << "\noccl_shadow_merge_fallbacks=" << occl.shadow_merge_fallbacks
                  << "\noccl_shadow_merge_reason=" << occl.shadow_merge_reason << "\noccl_steps=" << occl.steps
                  << "\noccl_cached=" << occl.cached << "\noccl_map_fallbacks=" << occl.map_fallbacks
                  << "\noccl_map_fallback_reason=" << occl.map_fallback_reason << "\n";
        const libvgcode::Interval &layers_range = gcode_viewer.get_layers_view_range();
        toolpaths << "layers_range=" << layers_range[0] << ',' << layers_range[1]
                  << "\nlayers_count=" << gcode_viewer.get_layers_zs().size() << "\n";
        // The moves slider's thumbs and last position, read back from it (empty outside the Preview)
        toolpaths << "moves_range=";
        if (Preview *host = render_preview(*canvas))
        {
            int lower = 0;
            int higher = 0;
            int min_pos = 0;
            int max_pos = 0;
            host->test_moves_slider_positions(lower, higher, min_pos, max_pos);
            toolpaths << lower << ',' << higher << ',' << max_pos;
        }
        toolpaths << "\n";
        // The feature types the viewer has hidden, read back from it
        toolpaths << "hidden_roles=";
        bool first_hidden = true;
        for (const RoleName &entry : ROLE_NAMES)
            if (!gcode_viewer.is_extrusion_role_visible(entry.role))
            {
                toolpaths << (first_hidden ? "" : ",") << entry.name;
                first_hidden = false;
            }
        toolpaths << "\n";
        const libvgcode::LoadPhaseStats &load = gcode_viewer.get_load_phase_stats();
        toolpaths << "load_convert_ms=" << load.convert_ms << "\nload_viewer_cpu_ms=" << load.viewer_cpu_ms
                  << "\nload_gl_upload_ms=" << load.gl_upload_ms << "\nload_gl_upload_bytes=" << load.gl_upload_bytes
                  << "\nload_cog_ms=" << load.cog_ms << "\nload_bounds_ms=" << load.bounds_ms
                  << "\nload_gcode_window_ms=" << load.gcode_window_ms << "\nload_total_ms=" << load.total_ms
                  << "\nload_vertices=" << load.vertices << "\n";
        toolpaths << "load_prepare_thread=" << (load.prepared_off_ui ? "slicing" : "ui")
                  << "\nload_prepare_fallback=" << load.prepare_fallback << "\nload_install_ms=" << load.install_ms
                  << "\nload_post_ms=" << load.post_ms << "\nload_first_frame_ms=" << load.first_frame_ms
                  << "\nui_max_stall_ms=" << load.ui_max_stall_ms << "\n";
        float release_free_ms = 0.0f;
        float release_heapmin_ms = 0.0f;
        Preview::last_release_times(release_free_ms, release_heapmin_ms);
        toolpaths << "load_install_swap_ms=" << load.install_swap_ms
                  << "\nload_install_enabled_ms=" << load.install_enabled_ms
                  << "\nload_install_colors_ms=" << load.install_colors_ms
                  << "\nload_view_index_ms=" << load.view_index_ms << "\nload_prepare_view_ms=" << load.prepare_view_ms
                  << "\nload_lists_prepared=" << (load.lists_prepared ? 1 : 0)
                  << "\nload_colors_prepared=" << (load.colors_prepared ? 1 : 0)
                  << "\nload_view_settings_changed=" << load.view_settings_changed
                  << "\nload_post_release_ms=" << load.post_release_ms
                  << "\nload_post_layers_range_ms=" << load.post_layers_range_ms
                  << "\nload_post_moves_slider_ms=" << load.post_moves_slider_ms
                  << "\nload_post_visible_range_ms=" << load.post_visible_range_ms
                  << "\nload_release_free_ms=" << release_free_ms << "\nload_release_heapmin_ms=" << release_heapmin_ms
                  << "\n";
        text += toolpaths.str();
    }
    if (probe)
    {
        const GCodeViewer &gcode_viewer = canvas->get_gcode_viewer();
        const libvgcode::VisibilityProbeStats &stats = gcode_viewer.get_visibility_probe_stats();
        std::ostringstream out;
        out << "probe_ran=" << (stats.ran ? 1 : 0) << "\nprobe_error=" << stats.error << "\nprobe_width=" << stats.width
            << "\nprobe_height=" << stats.height << "\nprobe_list_segments=" << stats.list_segments
            << "\nprobe_drawn_segments=" << stats.drawn_segments
            << "\nprobe_visible_segments=" << stats.visible_segments << "\nprobe_view_segments=" << stats.view_segments
            << "\nprobe_view_chunks=" << stats.view_chunks
            << "\nprobe_view_chunk_segments=" << stats.view_chunk_segments
            << "\nprobe_view_subcells=" << stats.view_subcells << "\nprobe_view_pixels=" << stats.view_pixels
            << "\nprobe_chunk_culled_subcells=" << stats.chunk_culled_subcells
            << "\nprobe_chunk_culled_pixels=" << stats.chunk_culled_pixels << "\nprobe_ms=" << stats.ms
            << "\nprobe_box_chunks_tested=" << stats.box_chunks_tested
            << "\nprobe_box_chunks_visible=" << stats.box_chunks_visible
            << "\nprobe_box_chunks_outside=" << stats.box_chunks_outside
            << "\nprobe_box_chunk_segments=" << stats.box_chunk_segments
            << "\nprobe_box_subcells_tested=" << stats.box_subcells_tested
            << "\nprobe_box_subcells_visible=" << stats.box_subcells_visible
            << "\nprobe_box_segments=" << stats.box_segments
            << "\nprobe_box_exact_subcells_visible=" << stats.box_exact_subcells_visible
            << "\nprobe_box_exact_segments=" << stats.box_exact_segments << "\nprobe_box_misses=" << stats.box_misses
            << "\nprobe_box_ms=" << stats.box_ms << "\nprobe_box4_subcells_visible=" << stats.box4_subcells_visible
            << "\nprobe_box4_segments=" << stats.box4_segments << "\nprobe_box4_misses=" << stats.box4_misses
            << "\nprobe_box8_subcells_visible=" << stats.box8_subcells_visible
            << "\nprobe_box8_segments=" << stats.box8_segments << "\nprobe_box8_misses=" << stats.box8_misses
            << "\nprobe_box4_chunks_visible=" << stats.box4_chunks_visible
            << "\nprobe_box4_chunk_segments=" << stats.box4_chunk_segments
            << "\nprobe_box4_chunk_misses=" << stats.box4_chunk_misses << "\nprobe_box_faces_ms=" << stats.box_faces_ms
            << "\nprobe_pc_chunks_tested=" << stats.pc_chunks_tested
            << "\nprobe_pc_chunks_visible=" << stats.pc_chunks_visible
            << "\nprobe_pc_subcells_tested=" << stats.pc_subcells_tested
            << "\nprobe_pc_subcells_visible=" << stats.pc_subcells_visible
            << "\nprobe_pc_segments=" << stats.pc_segments << "\nprobe_pc_misses=" << stats.pc_misses
            << "\nprobe_pc_enabled_segments=" << stats.pc_enabled_segments << "\nprobe_pc_ms=" << stats.pc_ms
            << "\nprobe_seg_tested=" << stats.seg_tested << "\nprobe_seg_visible=" << stats.seg_visible
            << "\nprobe_seg_misses=" << stats.seg_misses << "\nprobe_seg_owners=" << stats.seg_owners
            << "\nprobe_seg_ms=" << stats.seg_ms << "\nprobe_occl=" << (stats.occl ? 1 : 0)
            << "\nprobe_occl_drawn_segments=" << stats.occl_drawn_segments
            << "\nprobe_occl_missing_subcells=" << stats.occl_missing_subcells
            << "\nprobe_occl_missing_pixels=" << stats.occl_missing_pixels
            << "\nprobe_occl_missing_segments=" << stats.occl_missing_segments
            << "\nprobe_occl_error=" << stats.occl_error << "\nprobe_occl_xcheck_chunks=" << stats.occl_xcheck_chunks
            << "\nprobe_occl_xcheck_chunk_gpu_only=" << stats.occl_xcheck_chunk_gpu_only
            << "\nprobe_occl_xcheck_chunk_cpu_only=" << stats.occl_xcheck_chunk_cpu_only
            << "\nprobe_occl_xcheck_subcells=" << stats.occl_xcheck_subcells
            << "\nprobe_occl_xcheck_gpu_only=" << stats.occl_xcheck_gpu_only
            << "\nprobe_occl_xcheck_cpu_only=" << stats.occl_xcheck_cpu_only
            << "\nprobe_occl_xcheck_error=" << stats.occl_xcheck_error
            << "\nprobe_shadow_ran=" << (stats.shadow_ran ? 1 : 0) << "\nprobe_shadow_error=" << stats.shadow_error
            << "\nprobe_shadow_texels=" << stats.shadow_texels
            << "\nprobe_shadow_missing_texels=" << stats.shadow_missing_texels
            << "\nprobe_shadow_max_gap=" << stats.shadow_max_gap
            << "\nprobe_shadow_segments_drawn=" << stats.shadow_segments_drawn
            << "\nprobe_shadow_list_segments=" << stats.shadow_list_segments << "\nprobe_shadow_ms=" << stats.shadow_ms
            << "\n";
        text += out.str();
        write_probe_png(base + "_probe.png", gcode_viewer.get_visibility_probe_mask(), stats.width, stats.height);
    }
    if (const auto pfdump = step.keys.find("pfdump"); pfdump != step.keys.end() && pfdump->second == "1")
        write_prefilter_csv(base + "_pf.csv", canvas->get_gcode_viewer());

    const auto bench = step.keys.find("bench");
    const int frames = bench != step.keys.end() ? std::atoi(bench->second.c_str()) : 0;
    if (frames > 0)
    {
        // Each frame's time includes the GPU's work: the frame is finished before the clock stops. The occlusion step's
        // timings accumulate over these frames alone.
        canvas->get_gcode_viewer().reset_occlusion_bench();
        std::vector<double> ms;
        ms.reserve(size_t(frames));
        for (int i = 0; i < frames; ++i)
        {
            canvas->get_camera().rotate_on_sphere(0.2 * DEGREES, 0.0, false);
            canvas->set_as_dirty();
            const auto start = std::chrono::steady_clock::now();
            canvas->render();
            canvas->test_finish_gl();
            ms.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        std::sort(ms.begin(), ms.end());
        std::ostringstream out;
        out << "bench_frames=" << frames << "\nbench_median_ms=" << ms[ms.size() / 2]
            << "\nbench_p95_ms=" << ms[std::min(ms.size() - 1, (ms.size() * 95) / 100)] << "\n";
        // The occlusion step over the bench frames, per step
        const libvgcode::OcclusionStats &occl = canvas->get_gcode_viewer().get_occlusion_stats();
        const auto per_step = [](double total, size_t steps)
        {
            return steps > 0 ? total / double(steps) : 0.0;
        };
        const libvgcode::OcclusionBenchStats &camera = occl.camera_bench;
        const libvgcode::OcclusionBenchStats &shadow = occl.shadow_bench;
        out << "occl_bench_steps=" << camera.steps << "\noccl_bench_cached=" << camera.cached
            << "\noccl_bench_rounds_avg=" << per_step(double(camera.rounds), camera.steps)
            << "\noccl_bench_points_avg=" << per_step(double(camera.points), camera.steps)
            << "\noccl_bench_segments_avg=" << per_step(double(camera.segments), camera.steps)
            << "\noccl_bench_occluders_avg=" << per_step(double(camera.occluders), camera.steps)
            << "\noccl_bench_visible_avg=" << per_step(double(camera.visible), camera.steps)
            << "\noccl_bench_new_segments_avg=" << per_step(double(camera.new_segments), camera.steps)
            << "\noccl_bench_ms_avg=" << per_step(camera.ms, camera.steps)
            << "\noccl_bench_emit_ms=" << per_step(camera.emit_ms, camera.steps)
            << "\noccl_bench_depth_ms=" << per_step(camera.depth_ms, camera.steps)
            << "\noccl_bench_pyramid_ms=" << per_step(camera.pyramid_ms, camera.steps)
            << "\noccl_bench_test_ms=" << per_step(camera.test_ms, camera.steps)
            << "\noccl_bench_readback_ms=" << per_step(camera.readback_ms, camera.steps)
            << "\noccl_bench_list_ms=" << per_step(camera.list_ms, camera.steps)
            << "\noccl_bench_shadow_steps=" << shadow.steps
            << "\noccl_bench_shadow_ms_avg=" << per_step(shadow.ms, shadow.steps)
            << "\noccl_bench_shadow_all=" << shadow.all << "\noccl_bench_shadow_merged=" << shadow.merged
            << "\noccl_bench_shadow_residual_avg=" << per_step(double(shadow.residual_segments), shadow.merged) << "\n";
        text += out.str();

        const auto bench_pass = step.keys.find("bench_pass");
        if (bench_pass != step.keys.end() && bench_pass->second == "1")
        {
            // A second run of as many frames with a GPU finish at each pass boundary, orbiting back over the
            // same views; the finishes add stalls, so the timed total above stays the frame time of record
            RenderPassTimer::clear();
            RenderPassTimer::set_enabled(true);
            for (int i = 0; i < frames; ++i)
            {
                canvas->get_camera().rotate_on_sphere(-0.2 * DEGREES, 0.0, false);
                canvas->set_as_dirty();
                canvas->render();
            }
            RenderPassTimer::set_enabled(false);
            const std::vector<RenderPassTimer::Frame> pass_frames = RenderPassTimer::take_frames();

            // Pass names in the order first seen; a pass absent from a frame counts as 0 in that frame
            std::vector<std::string> names;
            for (const RenderPassTimer::Frame &frame : pass_frames)
                for (const auto &[name, value] : frame)
                    if (std::find(names.begin(), names.end(), name) == names.end())
                        names.push_back(name);
            auto median = [](std::vector<double> values)
            {
                if (values.empty())
                    return 0.0;
                std::sort(values.begin(), values.end());
                return values[values.size() / 2];
            };
            std::ostringstream passes;
            passes << "bench_pass_frames=" << pass_frames.size() << "\n";
            for (const std::string &name : names)
            {
                std::vector<double> values;
                values.reserve(pass_frames.size());
                for (const RenderPassTimer::Frame &frame : pass_frames)
                {
                    double value = 0.0;
                    for (const auto &[frame_name, frame_ms] : frame)
                        if (frame_name == name)
                            value = frame_ms;
                    values.push_back(value);
                }
                passes << "pass_" << name << "_ms=" << median(std::move(values)) << "\n";
            }
            std::vector<double> sums;
            sums.reserve(pass_frames.size());
            for (const RenderPassTimer::Frame &frame : pass_frames)
            {
                double sum = 0.0;
                for (const auto &[name, value] : frame)
                    sum += value;
                sums.push_back(sum);
            }
            passes << "pass_sum_ms=" << median(std::move(sums)) << "\n";
            text += passes.str();
        }
    }
    // The layer slider stepped down and back up after the capture and the bench, timed step by step
    if (const auto slide = step.keys.find("slide"); slide != step.keys.end())
        text += slide_layers(*canvas, std::atoi(slide->second.c_str()));
    write_text(base + ".txt", text);
    after_ms(50, [index]() { run_render_step(index + 1); });
}

void run_render_step(size_t index)
{
    if (index >= s_render_steps.size())
    {
        write_text(s_render_out + "/_done.txt", "steps=" + std::to_string(s_render_steps.size()) + "\n");
        after_ms(500, close_frame);
        return;
    }
    for (const auto &[key, value] : s_render_steps[index].keys)
        if (key != "bench" && key != "bench_pass" && key != "pfdump" && key != "probe" && key != "slide" &&
            key != "glrelease")
            s_render_state[key] = value;
    // A hide value naming anything but feature types ends the run
    std::set<libvgcode::EGCodeExtrusionRole> hidden_roles;
    std::string unknown;
    if (!parse_hidden_roles(render_value("hide", ""), hidden_roles, unknown))
    {
        write_text(s_render_out + "/_error.txt",
                   "line " + s_render_steps[index].name + ": hide names an unknown feature type: " + unknown + "\n");
        close_frame();
        return;
    }
    // A moves value that is not two fractions ends the run
    double moves_lo = 0.0;
    double moves_hi = 1.0;
    const std::string moves = render_value("moves", "0,1");
    if (!parse_moves_fractions(moves, moves_lo, moves_hi))
    {
        write_text(s_render_out + "/_error.txt",
                   "line " + s_render_steps[index].name + ": moves is not two fractions from 0 to 1: " + moves + "\n");
        close_frame();
        return;
    }
    // The line's state change runs with no GL context current, as after the window was deactivated
    if (const auto glrelease = s_render_steps[index].keys.find("glrelease");
        glrelease != s_render_steps[index].keys.end() && glrelease->second == "1")
        if (GLCanvas3D *canvas = render_canvas())
            canvas->release_gl_context();
    apply_render_state(hidden_roles, moves_lo, moves_hi);
    // Frames that settle the step: the legend reframes the scene on the frame after it changes, and a lighting
    // tier's shaders compile at the start of the next frame
    after_ms(300,
             [index]()
             {
                 if (GLCanvas3D *canvas = render_canvas())
                 {
                     canvas->render();
                     canvas->set_as_dirty();
                     canvas->render();
                 }
                 after_ms(300, [index]() { capture_render_step(index); });
             });
}

// How long no slice may be running, with no background update scheduled and no toolpaths, before the slice is taken
// to have ended without toolpaths. reslice() starts a valid slice before it returns, and Plater::is_slicing() holds
// from then until the UI event that takes the result, which loads the Preview in the same handler. A slice that will
// draw leaves this state only for a queued re-slice (one pending event) or the 100 ms background update timer; 5 s
// is fifty times the longer of the two. A slow slice never counts toward it: it is running the whole time.
constexpr int SLICE_IDLE_LIMIT_MS = 5000;
// The whole wait for toolpaths, which catches a slice that never ends. A multi-million segment print slices for
// longer than ten minutes in a debug build.
constexpr int SLICE_WAIT_LIMIT_MS = 60 * 60 * 1000;

// The first line of _error.txt when the slice left no toolpaths: what the active bed's print status tells
std::string no_toolpaths_reason()
{
    const std::string fit = " (does the project fit the selected printer's bed and height?)";
    switch (Luminary::s_print_statuses[Luminary::s_multiple_beds.get_active_bed()])
    {
    case Luminary::PrintStatus::empty:
        return "the slice produced no toolpaths: no object is inside the print volume" + fit;
    case Luminary::PrintStatus::outside:
        return "the slice produced no toolpaths: an object is partly outside the print volume" + fit;
    case Luminary::PrintStatus::invalid:
        return "the slice produced no toolpaths: the print settings are invalid";
    default:
        return "the slice produced no toolpaths (no object inside the print volume, or a slicing error?)";
    }
}

// Polls every 500 ms until the Preview has toolpaths. idle_ms counts the time no slice has been running or
// scheduled; waited_ms the whole wait.
void wait_for_toolpaths(int waited_ms, int idle_ms)
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
        return;
    GLCanvas3D *canvas = render_canvas();
    if (canvas != nullptr && plater->is_preview_shown() && canvas->get_gcode_viewer().has_data())
    {
        after_ms(1000, []() { run_render_step(0); });
        return;
    }
    if (plater->is_slicing() || plater->is_background_process_update_scheduled())
        idle_ms = 0;
    if (idle_ms >= SLICE_IDLE_LIMIT_MS)
    {
        write_text(s_render_out + "/_error.txt", no_toolpaths_reason() + "\n");
        close_frame();
        return;
    }
    if (waited_ms > SLICE_WAIT_LIMIT_MS)
    {
        write_text(s_render_out + "/_error.txt", "no toolpaths within 60 minutes of the slice\n");
        close_frame();
        return;
    }
    after_ms(500, [waited_ms, idle_ms]() { wait_for_toolpaths(waited_ms + 500, idle_ms + 500); });
}

void start_render_steps()
{
    s_render_steps = read_render_steps(env("PREFLIGHT_RENDER_STEPS"));
    s_render_out = env("PREFLIGHT_RENDER_OUT");
    if (s_render_out.empty())
        s_render_out = ".";
    // A reused output directory must not keep the previous run's ending, which the A/B gate reads as this run's
    boost::system::error_code ignored;
    boost::filesystem::remove(s_render_out + "/_done.txt", ignored);
    boost::filesystem::remove(s_render_out + "/_error.txt", ignored);
    // The viewer drops the per-vertex neighbour data after a load unless kept, and a pfdump line reads it: set before
    // the Preview first loads
    GCodeViewer::s_test_keep_prefilter_neighbours = std::any_of(s_render_steps.begin(), s_render_steps.end(),
                                                                [](const RenderStep &step)
                                                                {
                                                                    auto it = step.keys.find("pfdump");
                                                                    return it != step.keys.end() && it->second == "1";
                                                                });
    boost::filesystem::create_directories(s_render_out);
    const bool preview = std::any_of(s_render_steps.begin(), s_render_steps.end(),
                                     [](const RenderStep &step)
                                     {
                                         auto it = step.keys.find("view");
                                         return it != step.keys.end() && it->second == "preview";
                                     });
    if (!preview || wxGetApp().plater() == nullptr)
    {
        run_render_step(0);
        return;
    }
    wxGetApp().plater()->select_view_3D("Preview");
    wxGetApp().plater()->reslice();
    wait_for_toolpaths(0, 0);
}

// PREFLIGHT_DUMP_SIDEBAR=<dir>: the settings registry of every surface (the three sidebar panels in
// both layouts and both visibility modes, the three Settings pages), so two builds of the settings
// layout can be compared. PREFLIGHT_DUMP_SIDEBAR_SKIP_SIDEBAR and _SKIP_TABS leave out a half;
// PREFLIGHT_DUMP_SIDEBAR_KEEP leaves the window open after the dump.
void dump_registry(GUI_App &app, const std::string &dir)
{
    boost::filesystem::create_directories(dir);
    if (app.plater() != nullptr && std::getenv("PREFLIGHT_DUMP_SIDEBAR_SKIP_SIDEBAR") == nullptr)
        app.sidebar().dump_settings_registry(dir);
    if (std::getenv("PREFLIGHT_DUMP_SIDEBAR_SKIP_TABS") == nullptr)
        for (Tab *tab : app.tabs_list)
        {
            const char *name = tab->type() == Luminary::Preset::TYPE_PRINT      ? "print"
                               : tab->type() == Luminary::Preset::TYPE_FILAMENT ? "filament"
                               : tab->type() == Luminary::Preset::TYPE_PRINTER  ? "printer"
                                                                                : nullptr;
            if (name != nullptr)
                tab->dump_registry(dir + "/tab_" + name + ".txt");
        }
    // The frame closes after the start-up's own deferred work (the splash timer among it) has run
    if (std::getenv("PREFLIGHT_DUMP_SIDEBAR_KEEP") == nullptr)
        after_ms(2000, close_frame);
}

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
            std::snprintf(code, sizeof(code), "\\u%04x", c);
            escaped += code;
        }
        else
            escaped += c;
    }
    return escaped;
}

// Defined below with the key script's helpers
long long script_ms();
bool is_control_event(wxEventType type);
void write_event_line(std::ostream &out, wxEvent &event);

// PREFLIGHT_COMMAND_TRACE=<file>: a JSON line appended for every menu command (wxEVT_MENU), whichever window handles
// it. wx runs the filters once per event, at its first handler, so a command passed on through several handlers or up
// the window chain is written once; Event_Skip leaves its processing as it would be without the filter. The label is
// the menu bar item's with its accelerator text, empty for an id the menu bar does not hold. The control events
// write_event_line names are written too, one line each as their first handler receives them.
class CommandTrace : public wxEventFilter
{
public:
    explicit CommandTrace(const std::string &path) : m_out(path, std::ios::app | std::ios::binary) {}
    bool is_open() const { return m_out.is_open(); }

    int FilterEvent(wxEvent &event) override
    {
        if (event.GetEventType() != wxEVT_MENU)
        {
            if (is_control_event(event.GetEventType()))
                write_event_line(m_out, event);
            return Event_Skip;
        }
        // Through the top window, which wx clears when it is destroyed, as this filter outlives every frame
        wxString label;
        auto *frame = dynamic_cast<wxFrame *>(wxTheApp != nullptr ? wxTheApp->GetTopWindow() : nullptr);
        if (wxMenuBar *bar = frame != nullptr ? frame->GetMenuBar() : nullptr)
            if (const wxMenuItem *item = bar->FindItem(event.GetId()))
                label = item->GetItemLabel();
        const std::string escaped = json_escape(label.ToUTF8().data());
        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() -
                                                                              m_start);
        m_out << "{\"t_ms\": " << ms.count() << ", \"id\": " << event.GetId() << ", \"label\": \"" << escaped
              << "\", \"source\": \"menu\"}\n"
              << std::flush;
        return Event_Skip;
    }

private:
    boost::nowide::ofstream m_out;
    const std::chrono::steady_clock::time_point m_start = std::chrono::steady_clock::now();
};

// The key script's clock, set when the script starts; until then the process start, so a line an environment hook
// writes while no key script runs still carries a time
std::chrono::steady_clock::time_point s_script_start = std::chrono::steady_clock::now();

std::string trimmed(const std::string &text)
{
    const size_t first = text.find_first_not_of(" \t\r\n");
    if (first == std::string::npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

long long script_ms()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - s_script_start)
        .count();
}

std::string json_text(const char *name, const std::string &value)
{
    return std::string(", \"") + name + "\": \"" + json_escape(value) + "\"";
}

std::string json_int(const char *name, long long value)
{
    return std::string(", \"") + name + "\": " + std::to_string(value);
}

std::string to_utf8(const wxString &text)
{
    return std::string(text.ToUTF8().data());
}

// One line of the script's trace, appended to the file the command trace also appends to; `fields` are json_int and
// json_text pairs. Numbers go through std::to_string, so the locale never groups their digits.
void trace_script(const std::string &action, const std::string &fields)
{
    const std::string path = env("PREFLIGHT_COMMAND_TRACE");
    if (path.empty())
        return;
    boost::nowide::ofstream out(path, std::ios::app | std::ios::binary);
    out << "{\"t_ms\": " << std::to_string(script_ms()) << ", \"source\": \"script\", \"action\": \""
        << json_escape(action) << "\"" << fields << "}\n"
        << std::flush;
}

std::string yes_no(bool value)
{
    return value ? "yes" : "no";
}

// The kind a ui step's @<dialog> names a dialog by: save, unsaved, msg (every message dialog), dlg (any other dialog);
// empty for a window that is no dialog
std::string dialog_kind(const wxWindow *window)
{
    if (dynamic_cast<const SavePresetDialog *>(window) != nullptr)
        return "save";
    if (dynamic_cast<const UnsavedChangesDialog *>(window) != nullptr)
        return "unsaved";
    if (dynamic_cast<const MsgDialog *>(window) != nullptr)
        return "msg";
    if (dynamic_cast<const wxDialog *>(window) != nullptr)
        return "dlg";
    return std::string();
}

// The window's label, its tooltip when it has none (an icon button)
std::string label_or_tooltip(const wxWindow *window)
{
    const std::string label = to_utf8(window->GetLabel());
    return label.empty() ? to_utf8(window->GetToolTipText()) : label;
}

// The name of a dialog's standard return id, empty for another
std::string id_name(int id)
{
    switch (id)
    {
    case wxID_OK:
        return "ok";
    case wxID_CANCEL:
        return "cancel";
    case wxID_YES:
        return "yes";
    case wxID_NO:
        return "no";
    case wxID_APPLY:
        return "apply";
    case wxID_CLOSE:
        return "close";
    default:
        return std::string();
    }
}

// The combo whose open list the object is, null for any other object
::ComboBox *combo_of_list(wxObject *object)
{
    auto *window = dynamic_cast<wxWindow *>(object);
    auto *combo = window != nullptr ? dynamic_cast<::ComboBox *>(window->GetParent()) : nullptr;
    return combo != nullptr && static_cast<wxWindow *>(&combo->GetDropDown()) == window ? combo : nullptr;
}

// The control events the command trace writes
bool is_control_event(wxEventType type)
{
    return type == wxEVT_BUTTON || type == wxEVT_COMBOBOX || type == wxEVT_CHOICE || type == wxEVT_CHECKBOX ||
           type == wxEVT_RADIOBUTTON || type == wxEVT_TEXT || type == wxEVT_DATAVIEW_ITEM_VALUE_CHANGED ||
           type == wxEVT_SHOW || type == wxEVT_CLOSE_WINDOW;
}

// One line of the command trace for a control event as its first handler receives it, on the key script's clock:
// {"t_ms", "source": "event", "event": <kind>, <fields>}, kind and fields
//   button          id, name, label (its tooltip for an icon button), top_title (the title of its top-level window)
//   combobox, choice  name, list_of (the combo whose list sent it, else empty), index, item (the item's text)
//   checkbox, radio   name, label, value (1 or 0)
//   text            name, text; only for a window named door.*, as every field raises the event
//   dataview_value  name, row (a node of the unsaved-changes tree, "<type>/<full key>" for a row), column,
//                   value (1 ticked, 0 not)
//   dialog          kind (save, unsaved, msg or dlg), title, state (shown or hidden); on hide return_code and
//                   return_id (ok, cancel, yes, no, apply, close or empty)
//   close           name, can_veto: the main frame's close
void write_event_line(std::ostream &out, wxEvent &event)
{
    const wxEventType type = event.GetEventType();
    auto *window = dynamic_cast<wxWindow *>(event.GetEventObject());
    if (window == nullptr)
        return;
    const std::string name = to_utf8(window->GetName());
    std::string kind, fields;
    if (type == wxEVT_BUTTON)
    {
        const auto *top = dynamic_cast<const wxTopLevelWindow *>(wxGetTopLevelParent(window));
        kind = "button";
        fields = json_int("id", event.GetId()) + json_text("name", name) +
                 json_text("label", label_or_tooltip(window)) +
                 json_text("top_title", top != nullptr ? to_utf8(top->GetTitle()) : std::string());
    }
    else if (type == wxEVT_COMBOBOX || type == wxEVT_CHOICE)
    {
        const auto &command = static_cast<const wxCommandEvent &>(event);
        const ::ComboBox *owner = combo_of_list(window);
        kind = type == wxEVT_COMBOBOX ? "combobox" : "choice";
        fields = json_text("name", name) +
                 json_text("list_of", owner != nullptr ? to_utf8(owner->GetName()) : std::string()) +
                 json_int("index", command.GetInt()) + json_text("item", to_utf8(command.GetString()));
    }
    else if (type == wxEVT_CHECKBOX || type == wxEVT_RADIOBUTTON)
    {
        const auto &command = static_cast<const wxCommandEvent &>(event);
        kind = type == wxEVT_CHECKBOX ? "checkbox" : "radio";
        fields = json_text("name", name) + json_text("label", label_or_tooltip(window)) +
                 json_int("value", command.GetInt() != 0 ? 1 : 0);
    }
    else if (type == wxEVT_TEXT)
    {
        if (name.compare(0, 5, "door.") != 0)
            return;
        kind = "text";
        fields = json_text("name", name) +
                 json_text("text", to_utf8(static_cast<const wxCommandEvent &>(event).GetString()));
    }
    else if (type == wxEVT_DATAVIEW_ITEM_VALUE_CHANGED)
    {
        const auto &data = static_cast<const wxDataViewEvent &>(event);
        std::string row, value;
        if (auto *tree = dynamic_cast<DiffViewCtrl *>(window); tree != nullptr && data.GetItem().IsOk())
        {
            row = tree->node_for_test(data.GetItem());
            value = tree->model->IsEnabledItem(data.GetItem()) ? "1" : "0";
        }
        kind = "dataview_value";
        fields = json_text("name", name) + json_text("row", row) + json_int("column", data.GetColumn()) +
                 json_text("value", value);
    }
    else if (type == wxEVT_SHOW)
    {
        const auto *dialog = dynamic_cast<const wxDialog *>(window);
        if (dialog == nullptr)
            return;
        const bool shown = static_cast<const wxShowEvent &>(event).IsShown();
        kind = "dialog";
        fields = json_text("kind", dialog_kind(dialog)) + json_text("title", to_utf8(dialog->GetTitle())) +
                 json_text("state", shown ? "shown" : "hidden");
        if (!shown)
            fields += json_int("return_code", dialog->GetReturnCode()) +
                      json_text("return_id", id_name(dialog->GetReturnCode()));
    }
    else if (type == wxEVT_CLOSE_WINDOW)
    {
        if (wxTheApp == nullptr || window != wxGetApp().mainframe)
            return;
        kind = "close";
        fields = json_text("name", name) +
                 json_text("can_veto", yes_no(static_cast<const wxCloseEvent &>(event).CanVeto()));
    }
    else
        return;
    out << "{\"t_ms\": " << std::to_string(script_ms()) << ", \"source\": \"event\", \"event\": \"" << kind << "\""
        << fields << "}\n"
        << std::flush;
}

// The text cut at every `separator`, empty pieces kept
std::vector<std::string> split_at(const std::string &text, char separator)
{
    std::vector<std::string> pieces;
    size_t start = 0;
    for (;;)
    {
        const size_t end = text.find(separator, start);
        pieces.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos)
            return pieces;
        start = end + 1;
    }
}

// A whole number of one to nine digits, no sign and no space (a delay in milliseconds, an extruder number)
bool parse_digits(const std::string &text, int &number)
{
    if (text.empty() || text.size() > 9 || text.find_first_not_of("0123456789") != std::string::npos)
        return false;
    number = std::atoi(text.c_str());
    return true;
}

// The preset type a hook names: print, filament or printer
bool preset_type_of(const std::string &name, Preset::Type &type)
{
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

std::string preset_type_name(Preset::Type type)
{
    switch (type)
    {
    case Preset::TYPE_PRINT:
        return "print";
    case Preset::TYPE_FILAMENT:
        return "filament";
    case Preset::TYPE_PRINTER:
        return "printer";
    default:
        return std::to_string(static_cast<int>(type));
    }
}

// One assignment of PREFLIGHT_SET_OPTION in a tab's config: "<key>" sets the whole option from the value as a loaded
// value is set, "<name>#<i>" sets element i alone from the value's first element. The reason it was not applied,
// empty when it was. A key the tab's preset does not hold, or an element past the option's end, is refused, so the
// hook never adds an option or grows a vector.
std::string set_one_option(DynamicPrintConfig &config, const std::string &key, const std::string &value)
{
    const size_t hash = key.find('#');
    const std::string name = key.substr(0, hash);
    if (config.def() == nullptr || config.def()->get(name) == nullptr)
        return "undefined key " + key;
    ConfigOption *option = config.option(name);
    if (option == nullptr)
        return "not in the preset " + key;
    try
    {
        if (hash == std::string::npos)
        {
            config.set_deserialize_strict(name, value);
            return {};
        }
        const std::string index_text = key.substr(hash + 1);
        int index_number = 0;
        if (index_text.size() > 4 || !parse_digits(index_text, index_number))
            return "malformed index " + key;
        const size_t index = size_t(index_number);
        auto *vector = dynamic_cast<ConfigOptionVectorBase *>(option);
        if (vector == nullptr)
            return "not a vector " + key;
        if (index >= vector->size())
            return "index past the option's end " + key;
        std::unique_ptr<ConfigOption> element(option->clone());
        if (!element->deserialize(value) || static_cast<ConfigOptionVectorBase *>(element.get())->empty())
            return "value does not parse " + key;
        vector->set_at(element.get(), index, 0);
        return {};
    }
    catch (const std::exception &)
    {
        return "value does not parse " + key;
    }
}

} // namespace

// PREFLIGHT_SET_OPTION's entry at its time: the target's tab, for filament@<n> on extruder n first, then every
// assignment in the tab's edited preset, the tab's fields reloaded and its dirty state updated once any applied
void set_options(const std::string &target, const std::string &assignments)
{
    std::string fields = json_text("target", target);
    const size_t at = target.find('@');
    Preset::Type type = Preset::TYPE_INVALID;
    int extruder = -1;
    std::string target_error;
    if (!preset_type_of(target.substr(0, at), type))
        target_error = "unknown target";
    else if (at != std::string::npos)
    {
        int number = 0;
        if (type != Preset::TYPE_FILAMENT || !parse_digits(target.substr(at + 1), number) || number < 1)
            target_error = "unknown target";
        else
            extruder = number - 1;
    }
    Tab *tab = target_error.empty() ? wxGetApp().get_tab(type) : nullptr;
    if (target_error.empty() && (tab == nullptr || tab->get_config() == nullptr))
        target_error = "no tab";
    if (target_error.empty() && extruder >= 0)
    {
        auto *filament_tab = dynamic_cast<TabFilament *>(tab);
        if (filament_tab == nullptr || wxGetApp().preset_bundle == nullptr ||
            size_t(extruder) >= wxGetApp().preset_bundle->extruders_filaments.size())
            target_error = "no such extruder";
        else if (!filament_tab->set_active_extruder(extruder))
            target_error = "extruder not selected";
    }
    if (!target_error.empty())
    {
        trace_script("set_option", fields + json_text("set", "") + json_text("error", target_error));
        return;
    }

    std::string applied, errors;
    for (const std::string &piece : split_at(assignments, ';'))
    {
        const std::string assignment = trimmed(piece);
        if (assignment.empty())
            continue;
        const size_t equals = assignment.find('=');
        std::string error;
        if (equals == std::string::npos || equals == 0)
            error = "malformed assignment " + assignment;
        else
            error = set_one_option(*tab->get_config(), trimmed(assignment.substr(0, equals)),
                                   assignment.substr(equals + 1));
        std::string &list = error.empty() ? applied : errors;
        if (!list.empty())
            list += ";";
        list += error.empty() ? assignment : error;
    }
    if (!applied.empty())
    {
        tab->reload_config();
        tab->update_dirty();
    }
    fields += json_text("set", applied);
    if (!errors.empty())
        fields += json_text("error", errors);
    trace_script("set_option", fields);
}

namespace
{

// PREFLIGHT_SET_OPTION: each entry runs at its time; an entry with no time or no target is traced at once
void start_set_option(const std::string &spec)
{
    for (const std::string &piece : split_at(spec, '|'))
    {
        const std::string entry = trimmed(piece);
        if (entry.empty())
            continue;
        const size_t first = entry.find(':');
        const size_t second = first == std::string::npos ? std::string::npos : entry.find(':', first + 1);
        int ms = 0;
        if (second == std::string::npos || !parse_digits(trimmed(entry.substr(0, first)), ms))
        {
            trace_script("set_option", json_text("entry", entry) + json_text("error", "malformed entry"));
            continue;
        }
        const std::string target = trimmed(entry.substr(first + 1, second - first - 1));
        const std::string assignments = entry.substr(second + 1);
        after_ms(ms, [target, assignments]() { set_options(target, assignments); });
    }
}

// PREFLIGHT_UNSAVED_CHANGES as read
struct UnsavedChangesStep
{
    int ms = 0;
    // As written: "switch:<type>:<preset name>", "save" or "new_project"
    std::string path;
    // switch, save or new_project
    std::string kind;
    Preset::Type type = Preset::TYPE_INVALID;
    std::string preset;
    std::string answer;
    Action action = Action::Undef;
    std::vector<std::string> unticked;
};

// "<ms>:<path>:<answer>[:<keys>]"; false with the reason when it is malformed
bool parse_unsaved_changes(const std::string &spec, UnsavedChangesStep &step, std::string &error)
{
    const std::vector<std::string> parts = split_at(trimmed(spec), ':');
    if (!parse_digits(trimmed(parts.front()), step.ms))
    {
        error = "malformed time";
        return false;
    }
    size_t next = 0;
    if (parts.size() > 1 && parts[1] == "switch")
    {
        if (parts.size() < 5 || !preset_type_of(parts[2], step.type) || parts[3].empty())
        {
            error = "malformed switch path";
            return false;
        }
        step.kind = "switch";
        step.preset = parts[3];
        step.path = "switch:" + parts[2] + ":" + parts[3];
        next = 4;
    }
    else if (parts.size() > 1 && (parts[1] == "save" || parts[1] == "new_project"))
    {
        step.kind = parts[1];
        step.path = parts[1];
        next = 2;
    }
    else
    {
        error = "unknown path";
        return false;
    }
    if (next >= parts.size() || parts.size() > next + 2)
    {
        error = "malformed answer";
        return false;
    }
    step.answer = parts[next];
    if (step.answer == "save")
        step.action = Action::Save;
    else if (step.answer == "transfer")
        step.action = Action::Transfer;
    else if (step.answer == "discard")
        step.action = Action::Discard;
    else if (step.answer == "cancel")
        step.action = Action::Undef;
    else
    {
        error = "unknown answer";
        return false;
    }
    if (next + 1 < parts.size())
        for (const std::string &key : split_at(parts[next + 1], ','))
            if (const std::string name = trimmed(key); !name.empty())
                step.unticked.push_back(name);
    return true;
}

// The dialog's answer set, then the path entered as the user enters it: a preset switched in its tab, the Save the
// export of a configuration bundle asks for, or the Keep a new project asks for once its project save was declined
void run_unsaved_changes(const UnsavedChangesStep &step)
{
    std::string fields = json_text("path", step.path) + json_text("answer", step.answer);
    Tab *tab = step.kind == "switch" ? wxGetApp().get_tab(step.type) : nullptr;
    if (step.kind == "switch" && tab == nullptr)
    {
        trace_script("unsaved_changes", fields + json_text("error", "no tab"));
        return;
    }
    UnsavedChangesDialog::ScriptedAnswer answer;
    answer.action = step.action;
    answer.unticked_keys = step.unticked;
    UnsavedChangesDialog::set_scripted_answer(answer);

    bool result = false;
    if (step.kind == "switch")
        result = tab->select_preset(step.preset);
    else if (step.kind == "save")
        result = wxGetApp().check_and_save_current_preset_changes(
            _L("Exporting configuration bundle"),
            _L("Some presets are modified and the unsaved changes will not be exported into configuration bundle."),
            false, true);
    else
        result = wxGetApp().check_and_keep_current_preset_changes(
            _L("Creating a new project"),
            _L("Creating a new project while some presets are modified.") + "\n" +
                _L("You can keep presets modifications to the new project, discard them or save changes as new "
                   "presets.\nNote, if changes will be saved then new project wouldn't keep them"),
            ActionButtons::KEEP | ActionButtons::SAVE);

    std::string rows;
    for (const UnsavedChangesDialog::ScriptedRow &row : UnsavedChangesDialog::last_scripted_rows())
    {
        if (!rows.empty())
            rows += "|";
        rows += preset_type_name(row.type) + "/" + row.key + "=" + (row.ticked ? "1" : "0");
    }
    fields += json_text("taken", UnsavedChangesDialog::scripted_answer_taken() ? "yes" : "no") +
              json_text("rows", rows) + json_text("result", result ? "yes" : "no");
    trace_script("unsaved_changes", fields);
}

#ifdef _WIN32
// PREFLIGHT_KEY_SCRIPT=<ms>:<action>[;<ms>:<action>...]: actions run at those times after the script starts (once the
// command-line project has loaded, or once the window is up when there is none), in ascending time, equal times in the
// order given. Each appends a JSON line to the PREFLIGHT_COMMAND_TRACE file:
// {"t_ms": <ms since the start>, "source": "script", "action": "<action>", <fields>}. The actions and their fields:
//   select          the first object selected as a click in the object list selects it (objects, selected)
//   deselect        the selection cleared in the 3D view (objects, selected)
//   count           (objects, selected)
//   add_shape       a Box added as the bed's context menu adds it (objects, selected)
//   refresh         every menu bar item's state updated, as opening every menu would (edit_accels: the Edit menu's
//                   accelerator count; edit_accel_keys: those accelerators comma-separated, each as
//                   wxAcceleratorEntry::ToRawString names it, untranslated, e.g. Ctrl+Delete)
//   focus:canvas, focus:list, focus:field   the frame brought to the foreground, then the focus put on the 3D view, the
//                   object list or the sidebar's first shown, enabled and editable text field (focus_is, focus_class,
//                   focus_name)
//   click_object    the frame brought to the foreground, the cursor moved onto the first object (its first instance's
//                   bounding box center through the camera) and a left click STEP_MS later (x, y, foreground); a second
//                   line follows 300 ms after the click (selected, focus_is, focus_class, focus_name), or at once with
//                   the reason when nothing was clicked
//   click_field:<row>, click_beside:<row>   the frame brought to the foreground and the cursor moved onto the text
//                   field of the calibration window's Number or Run row <row> as its last frame drew it, half the
//                   field's height in front of its right end (click_field) or two pixels left of its left end
//                   (click_beside), at the middle of its height; STEP_MS later a frame drawn and one line (rect: the
//                   field's left, top, width and height in canvas pixels; x, y; want_mouse; foreground), and a left
//                   click as click_object's, with its second line, only where ImGui wants the mouse; nothing is sent
//                   where it does not, or where the last frame drew no such field (error "no field drawn")
//   pointer:off     the cursor moved onto the main frame two pixels above the 3D view canvas's top edge, at the
//                   canvas's middle across, with no button and nothing brought forward, so it also runs while a modal
//                   dialog is shown (x, y, foreground); nothing is moved where the 3D view is missing or not shown, or
//                   where this process does not own the foreground
//   key:<keys>     [ctrl+][shift+][alt+] in any order, then del, numpad_del, back, esc, tab, enter, ins, home, end,
//                   pgup, pgdn, left, right, up, down, f1..f12, 0..9 or a..z, pressed and released (keys, foreground,
//                   focus_is, focus_class, focus_name, focus_top, imgui_capture)
//   gizmo:cut       the Cut gizmo opened on the selection as its toolbar button opens it (gizmo)
//   state           (gizmo, sidebar_collapsed and, while a text field has the focus, field_text)
//   filaments       (filaments: every extruder slot's filament joined by |; active: the Filament tab's extruder,
//                   from 0, -1 when unknown; collection: the preset the filament collection edits)
//   presets:<type>  <type> print, filament or printer (names: the collection's presets after the default ones, in its
//                   order, joined by |; selected; edited)
//   rename_check:<type>:<name>   the type's rename dialog built without being shown, <name> set as typing sets it,
//                   then destroyed (verdict: valid, warning or invalid; ok_enabled; info: the line under the field)
//   rename:<type>:<name>   the type's tab renames its selected preset without asking (renamed)
//   option:<type>:<key>    (edited, saved: the key's serialized value in the edited and in the selected preset)
//   select:range:<n>   the first object's n-th height range (from 1, in the order of its ranges) selected through its
//                   row as a click selects it (selected: yes when the list then holds the row as its selection)
//   select:layers   the first object's "Layers" item selected the same way (selected)
//   ranges          the first object's height ranges (ranges: the model's count; listed: the rows under "Layers";
//                   extruders, heights: each range's extruder and layer_height serialized, "-" for a missing one;
//                   object_extruder; shown: each listed row's extruder text as the list shows it; lists joined by |)
//   range_height:<mm>   the layer height editor's commit for the selected range, or for the only range when "Layers"
//                   is selected (stored: what the commit returned, yes or no)
//   focus:setting:<key>[@<n>]   the frame brought forward and the focus put on the row of key in the sidebar panel
//                   shown on screen; @<n> the Printer panel's row of extruder n, from 1, that extruder selected first
//                   (panel, shown, enabled, foreground, the focus fields, field_text: the text the row's control shows);
//                   nothing is focused on a row not shown or disabled
//   focus:page:<type>:<key>   the frame brought forward and the focus put on the field of key on the tab's shown page
//                   (a spin field: its text control); nothing is set (key, field, field_shown, field_enabled,
//                   foreground, the focus fields); nothing is focused on a field not shown or disabled
//   type:<text>     the frame brought forward, the text sent as Unicode key events to the focused window, nothing
//                   selected first and no Enter (text, units: the UTF-16 units, foreground, the focus fields)
//   setting:<type>:<key>   (value: the text a one-line field edits in the edited preset; entries: the option's list
//                   size, 1 for an option that is no list)
//   undo:setting:<type>:<key>   the row's undo mark clicked (clicked, edited: the key serialized in the edited preset)
//   tick:setting:<key>:<0|1>   the Filament panel row's tick box set as a click sets it (value, edited)
//   page:<type>:<key>[=<text>]   with =, the text put into the field of key on the tab's shown page (a text field, a
//                   list field or a spin field) and the field's own commit run, as its focus loss runs it (a spin
//                   field: its spinner's text control's Enter event processed; a closed list: the item whose label
//                   is the text picked through its list's event, as a click picks it, error "no such item" when
//                   none is); without, nothing set (key, field: TextCtrl, Choice or SpinCtrl, field_shown,
//                   field_enabled, set, shown: the text the field shows, edited; option no for a spin field the
//                   preset does not hold)
//   override:<key>=<text>   with the override panel open, its row of key ticked and the text committed (key, set,
//                   stored: the first object's own value serialized, "-" when it holds none)
//   import_orca:<file>   the OrcaSlicer import run on <file> from the step after its file picker
//                   (import_orca_bundle_file), from a queued call, so the script goes on and drives the windows the
//                   import opens (file; exists: whether the file is there; delivery queued); a second line of the
//                   same action follows once the import has returned (returned yes). The import's first warning and
//                   its file picker are not shown
//   ui:<verb>[:<arg>]...[@<dialog>]   a control reached by its name (PREFLIGHT_DOOR_NAME) through its own event, as
//                   a click or a pick reaches it; <dialog> is <kind>[=<title part>][~<text part>], kind save, unsaved,
//                   msg, dlg or none. With @<dialog> the top modal dialog must be of that kind and hold the parts, and
//                   the target is looked up in it (id.ok, id.cancel, id.yes, id.no, id.apply and id.close too); without
//                   @ in the main frame and the settings window, and a shown modal dialog refuses the step. Nothing is
//                   sent to a control not shown on screen or disabled. Verbs: page:<type>[:<page title>], page:plater;
//                   press:<target> (a button; refused target_gone, focus_moved target_destroyed, when the focus move's
//                   commit destroyed it); pick:<target>:<item text>; set:<target>:<text>;
//                   tick:<type>/<full key>:<0|1>@unsaved; read (the top modal dialog, a dialog shown or none:
//                   frame_shown, the main frame's IsShown(), and frame_enabled, its window's native enabled state,
//                   beside the dialog's own fields), read:<target>; shown. Every
//                   line holds found, shown, enabled, sent, refused, top, top_title, target_class, target_type and
//                   target_label, then the verb's own fields
//   close           the main frame closed as a forced close does; the script ends there
//   close:ask       the main frame closed as the user's close does, the vetoable Close(false), from a queued call as
//                   PREFLIGHT_CLOSE_WHEN makes it; the script goes on
//   close:twice     two calls queued at once, each the main frame's vetoable Close(false): the second is dispatched
//                   before any idle deletes the frame; the script ends there
//   end_session     the session ended as PREFLIGHT_END_SESSION_AT_MS ends it, at the script's time; the script goes on
// The preset actions send no input and need no foreground. The key, the typed text and the click are real input
// (SendInput), so they pass the menu bar's accelerators and the focused window as a user's do. Nothing is sent unless
// this process owns the foreground window (foreground "no"). focus_is is canvas, field (a wxTextCtrl), list (the object list or a window
// inside it), other or none; gizmo is cut, none or the gizmo type's number. A step that cannot run adds "error" with the reason.
// A verb that brings the frame forward brings the top modal dialog forward instead while one is shown, since that
// dialog disables the main frame and takes the keys. focus_top is dialog (the focus lies in the top modal dialog),
// frame (in the main frame), other (in another window of this process) or none.
struct ScriptStep
{
    int ms = 0;
    std::string action;
    // Why the step cannot run, found when the script was read
    std::string error;
};
std::vector<ScriptStep> s_script;
bool s_script_started = false;

// The script's steps in ascending time; a step whose time is not a whole number of milliseconds runs first and
// reports itself malformed
std::vector<ScriptStep> parse_key_script(const std::string &value)
{
    std::vector<ScriptStep> steps;
    std::istringstream entries(value);
    for (std::string entry; std::getline(entries, entry, ';');)
    {
        entry = trimmed(entry);
        if (entry.empty())
            continue;
        ScriptStep step;
        const size_t colon = entry.find(':');
        const std::string ms_text = colon == std::string::npos ? std::string() : trimmed(entry.substr(0, colon));
        step.action = colon == std::string::npos ? entry : trimmed(entry.substr(colon + 1));
        if (!ms_text.empty() && ms_text.size() <= 9 && ms_text.find_first_not_of("0123456789") == std::string::npos)
            step.ms = std::atoi(ms_text.c_str());
        else
            step.error = "malformed step";
        steps.push_back(std::move(step));
    }
    std::stable_sort(steps.begin(), steps.end(), [](const ScriptStep &a, const ScriptStep &b) { return a.ms < b.ms; });
    return steps;
}

long long selected_count(Plater &plater)
{
    return static_cast<long long>(plater.canvas3D()->get_selection().get_object_idxs().size());
}

// The objects in the model and the objects the selection holds
std::string selection_fields(Plater &plater)
{
    return json_int("objects", static_cast<long long>(plater.model().objects.size())) +
           json_int("selected", selected_count(plater));
}

// Which window has the keyboard focus: the 3D view's canvas, a text field, the object list (the list puts its focus
// on a window inside it), another window or none
std::string focus_fields(Plater &plater)
{
    wxWindow *focus = wxWindow::FindFocus();
    if (focus == nullptr)
        return json_text("focus_is", "none") + json_text("focus_class", "") + json_text("focus_name", "");
    const wxWindow *canvas = plater.canvas3D()->get_wxglcanvas();
    const wxWindow *list = wxGetApp().obj_list();
    std::string is = "other";
    if (focus == canvas)
        is = "canvas";
    else if (focus->IsKindOf(CLASSINFO(wxTextCtrl)))
        is = "field";
    else
        for (const wxWindow *window = focus; window != nullptr; window = window->GetParent())
            if (window == list)
            {
                is = "list";
                break;
            }
    return json_text("focus_is", is) +
           json_text("focus_class", to_utf8(wxString(focus->GetClassInfo()->GetClassName()))) +
           json_text("focus_name", to_utf8(focus->GetName()));
}

// Whether ImGui asks for the keyboard, read from its one context as the 3D view's key handling reads it
std::string imgui_capture()
{
    if (ImGui::GetCurrentContext() == nullptr)
        return "not determined";
    return ImGui::GetIO().WantCaptureKeyboard ? "yes" : "no";
}

std::string gizmo_name(Plater &plater)
{
    const GLGizmosManager::EType type = plater.canvas3D()->get_gizmos_manager().get_current_type();
    if (type == GLGizmosManager::Cut)
        return "cut";
    if (type == GLGizmosManager::Undefined)
        return "none";
    return std::to_string(static_cast<int>(type));
}

// Defined with the ui steps below
wxDialog *top_modal_dialog();

// True when the foreground window belongs to this process
bool foreground_is_ours()
{
    DWORD process = 0;
    if (HWND foreground = ::GetForegroundWindow())
        ::GetWindowThreadProcessId(foreground, &process);
    return process == ::GetCurrentProcessId();
}

// The window a user's key meets made the foreground window: the top modal dialog while one is shown, since it disables
// the main frame, else the main frame; true when the foreground window then belongs to this process
bool bring_to_front()
{
    wxWindow *target = top_modal_dialog();
    if (target == nullptr)
        target = wxGetApp().mainframe;
    if (target == nullptr)
        return false;
    ::SetForegroundWindow((HWND) target->GetHWND());
    return foreground_is_ours();
}

// The first text field under `parent`, depth first, that is shown, enabled and editable
wxTextCtrl *first_text_field(wxWindow *parent)
{
    for (wxWindow *child : parent->GetChildren())
    {
        if (child->IsKindOf(CLASSINFO(wxTextCtrl)))
        {
            auto *text = static_cast<wxTextCtrl *>(child);
            if (text->IsShownOnScreen() && text->IsEnabled() && text->IsEditable())
                return text;
        }
        if (wxTextCtrl *text = first_text_field(child))
            return text;
    }
    return nullptr;
}

void script_focus(Plater &plater, const std::string &action, const std::string &target)
{
    wxWindow *window = nullptr;
    if (target == "canvas")
        window = plater.canvas3D()->get_wxglcanvas();
    else if (target == "list")
        window = wxGetApp().obj_list();
    else if (target == "field")
    {
        window = first_text_field(&wxGetApp().sidebar());
        if (window == nullptr)
        {
            trace_script(action, json_text("error", "no text field shown"));
            return;
        }
    }
    else
    {
        trace_script(action, json_text("error", "unknown action"));
        return;
    }
    // Brought forward first, so the frame's activation cannot move the focus after it is set
    bring_to_front();
    window->SetFocus();
    trace_script(action, focus_fields(plater));
}

// SendInput's absolute coordinate of a virtual screen pixel's center: 0..65535 across the virtual screen
LONG absolute_coordinate(int pixel, int origin, int extent)
{
    if (extent <= 0)
        return 0;
    return LONG(std::clamp<long long>((static_cast<long long>(pixel - origin) * 65536 + 32768) / extent, 0, 65535));
}

// The second line of click_object: what the selection holds and where the focus is after the click, or why nothing
// was clicked
void trace_click_result(const std::string &action, const std::string &error)
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
    {
        trace_script(action, json_text("error", "no plater"));
        return;
    }
    std::string fields = json_int("selected", selected_count(*plater)) + focus_fields(*plater);
    if (!error.empty())
        fields += json_text("error", error);
    trace_script(action, fields);
}

// The click, sent once the 3D view has rendered with the cursor over the object (its hover state, which a left press
// selects, comes from that render), only while this process owns the foreground and the canvas is under the cursor
void click_at(const std::string &action, const wxPoint &target)
{
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
    {
        trace_script(action, json_text("error", "no plater"));
        return;
    }
    POINT cursor{};
    ::GetCursorPos(&cursor);
    std::string error;
    if (!bring_to_front())
        error = "not in the foreground";
    else if (std::abs(cursor.x - target.x) > 1 || std::abs(cursor.y - target.y) > 1)
        error = "the cursor is at " + std::to_string(cursor.x) + "," + std::to_string(cursor.y);
    else if (::WindowFromPoint(cursor) != (HWND) plater->canvas3D()->get_wxglcanvas()->GetHWND())
        error = "another window is under the cursor";
    if (!error.empty())
    {
        trace_click_result(action, error);
        return;
    }
    // SendInput's buttons are the physical ones: with the buttons swapped, the right one clicks as the left
    const bool swapped = ::GetSystemMetrics(SM_SWAPBUTTON) != 0;
    INPUT clicks[2] = {};
    clicks[0].type = INPUT_MOUSE;
    clicks[0].mi.dwFlags = swapped ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_LEFTDOWN;
    clicks[1].type = INPUT_MOUSE;
    clicks[1].mi.dwFlags = swapped ? MOUSEEVENTF_RIGHTUP : MOUSEEVENTF_LEFTUP;
    if (::SendInput(2, clicks, sizeof(INPUT)) != 2)
    {
        trace_click_result(action, "SendInput did not insert the click");
        return;
    }
    after_ms(300, [action]() { trace_click_result(action, ""); });
}

// The first object's projected position: world to clip space through the camera of the last frame, to normalized
// device coordinates, to the viewport's pixels in the GL window (y up), to client pixels (y down), to the screen. The
// process is per-monitor DPI aware and the canvas has no content scale on Windows, so all of these are physical pixels,
// as SendInput's virtual screen is.
void script_click_object(Plater &plater, const std::string &action)
{
    const bool foreground = bring_to_front();
    const Model &model = plater.model();
    wxWindow *window = plater.canvas3D()->get_wxglcanvas();
    std::string fields;
    std::string error;
    wxPoint screen;
    if (model.objects.empty() || model.objects.front()->instances.empty())
        error = "no object";
    else
    {
        const Camera &camera = plater.canvas3D()->get_camera();
        const Vec3d center = model.objects.front()->instance_bounding_box(0).center();
        const Vec4d clip = camera.get_projection_matrix().matrix() * camera.get_view_matrix().matrix() *
                           Vec4d(center.x(), center.y(), center.z(), 1.0);
        const std::array<int, 4> &viewport = camera.get_viewport();
        const wxSize client = window->GetClientSize();
        if (clip.w() <= 0.0)
            error = "the object is behind the camera";
        else
        {
            const double gl_x = viewport[0] + (clip.x() / clip.w() + 1.0) * 0.5 * viewport[2];
            const double gl_y = viewport[1] + (clip.y() / clip.w() + 1.0) * 0.5 * viewport[3];
            const wxPoint point(int(std::floor(gl_x)), int(std::floor(double(client.y) - gl_y)));
            if (point.x < 0 || point.y < 0 || point.x >= client.x || point.y >= client.y)
                error = "the object is outside the 3D view";
            else
            {
                screen = window->ClientToScreen(point);
                fields = json_int("x", screen.x) + json_int("y", screen.y);
            }
        }
    }
    fields += json_text("foreground", foreground ? "yes" : "no");
    if (error.empty() && foreground)
    {
        INPUT move = {};
        move.type = INPUT_MOUSE;
        move.mi.dx = absolute_coordinate(screen.x, ::GetSystemMetrics(SM_XVIRTUALSCREEN),
                                         ::GetSystemMetrics(SM_CXVIRTUALSCREEN));
        move.mi.dy = absolute_coordinate(screen.y, ::GetSystemMetrics(SM_YVIRTUALSCREEN),
                                         ::GetSystemMetrics(SM_CYVIRTUALSCREEN));
        move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        if (::SendInput(1, &move, sizeof(INPUT)) != 1)
            error = "SendInput did not insert the move";
    }
    if (!error.empty())
        fields += json_text("error", error);
    trace_script(action, fields);
    if (!error.empty() || !foreground)
    {
        trace_click_result(action, error.empty() ? "not in the foreground" : error);
        return;
    }
    after_ms(STEP_MS, [action, screen]() { click_at(action, screen); });
}

// A rectangle as the calibration window's probe writes one: [left, top, width, height]
std::string json_rect(const char *name, const Luminary::CalibrationRect &rect)
{
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out << std::setprecision(10) << ", \"" << name << "\": [" << rect.left << ", " << rect.top << ", " << rect.width
        << ", " << rect.height << "]";
    return out.str();
}

// click_field and click_beside: the cursor moved onto the text field of the calibration window's Number or Run row
// (half its height in front of its right end, where a press puts the caret behind the text) or two pixels left of it,
// at the middle of its height. STEP_MS later a frame is drawn, so ImGui answers for the cursor where it now stands, and
// the click is sent through click_at only where ImGui wants the mouse. The canvas pixels are the window's own, and
// taken to the screen as click_object takes them.
void script_click_field(Plater &plater, const std::string &action, const std::string &row_id, bool beside)
{
    Luminary::CalibrationRect rect;
    if (!plater.calibration_window_field_rect(row_id, rect))
    {
        trace_script(action, json_text("error", "no field drawn"));
        return;
    }
    wxWindow *window = plater.canvas3D()->get_wxglcanvas();
    const double middle = rect.top + rect.height / 2.0;
    const double across = beside ? rect.left - 2.0 : rect.left + rect.width - rect.height / 2.0;
    const wxPoint point(int(std::floor(across)), int(std::floor(middle)));
    const wxSize client = window->GetClientSize();
    const wxPoint screen = window->ClientToScreen(point);
    const bool foreground = bring_to_front();
    std::string fields = json_rect("rect", rect) + json_int("x", screen.x) + json_int("y", screen.y);
    std::string error;
    if (point.x < 0 || point.y < 0 || point.x >= client.x || point.y >= client.y)
        error = "the point is outside the 3D view";
    else if (!foreground)
        error = "not in the foreground";
    else
    {
        INPUT move = {};
        move.type = INPUT_MOUSE;
        move.mi.dx = absolute_coordinate(screen.x, ::GetSystemMetrics(SM_XVIRTUALSCREEN),
                                         ::GetSystemMetrics(SM_CXVIRTUALSCREEN));
        move.mi.dy = absolute_coordinate(screen.y, ::GetSystemMetrics(SM_YVIRTUALSCREEN),
                                         ::GetSystemMetrics(SM_CYVIRTUALSCREEN));
        move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        if (::SendInput(1, &move, sizeof(INPUT)) != 1)
            error = "SendInput did not insert the move";
    }
    if (!error.empty())
    {
        trace_script(action, fields + json_text("foreground", yes_no(foreground)) + json_text("error", error));
        return;
    }
    after_ms(STEP_MS,
             [action, screen, fields]()
             {
                 Plater *plater = wxGetApp().plater();
                 if (plater == nullptr)
                 {
                     trace_script(action, fields + json_text("error", "no plater"));
                     return;
                 }
                 GLCanvas3D *canvas = plater->canvas3D();
                 canvas->set_as_dirty();
                 canvas->render();
                 const bool want_mouse = ImGui::GetCurrentContext() != nullptr && ImGuiPureWrap::want_mouse();
                 const bool foreground = bring_to_front();
                 std::string line = fields + json_text("want_mouse", yes_no(want_mouse)) +
                                    json_text("foreground", yes_no(foreground));
                 if (!want_mouse)
                     line += json_text("error", "ImGui does not want the mouse");
                 trace_script(action, line);
                 if (want_mouse)
                     click_at(action, screen);
             });
}

// pointer:off: the cursor moved onto the main frame two pixels above the 3D view canvas's top edge, at the canvas's
// middle across, so no later mouse event goes to the canvas. Nothing is pressed and nothing brought forward, so it runs
// while a modal dialog is shown. The point is taken to the screen as click_object takes its point.
void script_pointer_off(Plater &plater, const std::string &action)
{
    GLCanvas3D *canvas = plater.canvas3D();
    wxWindow *window = canvas != nullptr ? canvas->get_wxglcanvas() : nullptr;
    if (window == nullptr)
    {
        trace_script(action, json_text("error", "no 3D view"));
        return;
    }
    if (!window->IsShownOnScreen())
    {
        trace_script(action, json_text("error", "the 3D view is not shown"));
        return;
    }
    const wxSize client = window->GetClientSize();
    const wxPoint screen = window->ClientToScreen(wxPoint(client.x / 2, -2));
    const bool foreground = foreground_is_ours();
    const std::string fields = json_int("x", screen.x) + json_int("y", screen.y) +
                               json_text("foreground", yes_no(foreground));
    std::string error;
    if (!foreground)
        error = "not in the foreground";
    else
    {
        INPUT move = {};
        move.type = INPUT_MOUSE;
        move.mi.dx = absolute_coordinate(screen.x, ::GetSystemMetrics(SM_XVIRTUALSCREEN),
                                         ::GetSystemMetrics(SM_CXVIRTUALSCREEN));
        move.mi.dy = absolute_coordinate(screen.y, ::GetSystemMetrics(SM_YVIRTUALSCREEN),
                                         ::GetSystemMetrics(SM_CYVIRTUALSCREEN));
        move.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
        if (::SendInput(1, &move, sizeof(INPUT)) != 1)
            error = "SendInput did not insert the move";
    }
    trace_script(action, error.empty() ? fields : fields + json_text("error", error));
}

struct KeyStroke
{
    std::vector<WORD> modifiers;
    WORD key = 0;
    bool extended = false;
};

// A key action's keys: ctrl+, shift+ and alt+ in any order, then the key; false for a key it does not name
bool parse_keystroke(std::string keys, KeyStroke &stroke)
{
    std::transform(keys.begin(), keys.end(), keys.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    static const std::pair<std::string, WORD> modifiers[] = {{"ctrl+", WORD(VK_CONTROL)},
                                                             {"shift+", WORD(VK_SHIFT)},
                                                             {"alt+", WORD(VK_MENU)}};
    for (bool found = true; found;)
    {
        found = false;
        for (const auto &[prefix, vk] : modifiers)
            if (keys.compare(0, prefix.size(), prefix) == 0)
            {
                stroke.modifiers.push_back(vk);
                keys.erase(0, prefix.size());
                found = true;
            }
    }
    // Delete, Insert, Home, End, PgUp, PgDn and the arrows are extended keys. The numpad's Delete (NumLock off) is
    // VK_DELETE without the flag, which wx reports as WXK_NUMPAD_DELETE.
    struct Named
    {
        const char *name;
        WORD vk;
        bool extended;
    };
    static const Named named[] = {
        {"del", VK_DELETE, true},  {"numpad_del", VK_DELETE, false},
        {"back", VK_BACK, false},  {"esc", VK_ESCAPE, false},
        {"tab", VK_TAB, false},    {"enter", VK_RETURN, false},
        {"ins", VK_INSERT, true},  {"home", VK_HOME, true},
        {"end", VK_END, true},     {"pgup", VK_PRIOR, true},
        {"pgdn", VK_NEXT, true},   {"left", VK_LEFT, true},
        {"right", VK_RIGHT, true}, {"up", VK_UP, true},
        {"down", VK_DOWN, true},
    };
    for (const Named &entry : named)
        if (keys == entry.name)
        {
            stroke.key = entry.vk;
            stroke.extended = entry.extended;
            return true;
        }
    // A digit's and a letter's virtual key is its upper-case character
    if (keys.size() == 1 && (std::isdigit(static_cast<unsigned char>(keys[0])) || (keys[0] >= 'a' && keys[0] <= 'z')))
    {
        stroke.key = WORD(std::toupper(static_cast<unsigned char>(keys[0])));
        return true;
    }
    if (keys.size() >= 2 && keys[0] == 'f')
    {
        const int number = std::atoi(keys.c_str() + 1);
        if (number >= 1 && number <= 12 && keys == "f" + std::to_string(number))
        {
            stroke.key = WORD(VK_F1 + number - 1);
            return true;
        }
    }
    return false;
}

// The modifiers down, the key down and up, the modifiers up: one sequence, so no key is left down
std::vector<INPUT> keystroke_inputs(const KeyStroke &stroke)
{
    std::vector<INPUT> inputs;
    const auto add = [&inputs](WORD vk, bool extended, bool up)
    {
        INPUT input = {};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = vk;
        input.ki.wScan = WORD(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
        DWORD flags = 0;
        if (extended)
            flags |= KEYEVENTF_EXTENDEDKEY;
        if (up)
            flags |= KEYEVENTF_KEYUP;
        input.ki.dwFlags = flags;
        inputs.push_back(input);
    };
    for (const WORD vk : stroke.modifiers)
        add(vk, false, false);
    add(stroke.key, stroke.extended, false);
    add(stroke.key, stroke.extended, true);
    for (auto it = stroke.modifiers.rbegin(); it != stroke.modifiers.rend(); ++it)
        add(*it, false, true);
    return inputs;
}

// The focus and ImGui's keyboard capture are traced as the key meets them, after the frame, or the top modal dialog
// while one is shown, was brought forward
void script_key(Plater &plater, const std::string &action, const std::string &keys)
{
    KeyStroke stroke;
    if (!parse_keystroke(keys, stroke))
    {
        trace_script(action, json_text("keys", keys) + json_text("error", "unknown key"));
        return;
    }
    const bool foreground = bring_to_front();
    // The top-level window that holds the focus: the top modal dialog, the main frame, another window or none
    std::string focus_top = "none";
    if (wxWindow *focus = wxWindow::FindFocus())
    {
        const wxWindow *focus_parent = wxGetTopLevelParent(focus);
        const wxWindow *modal = top_modal_dialog();
        const wxWindow *frame = wxGetApp().mainframe;
        if (modal != nullptr && focus_parent == modal)
            focus_top = "dialog";
        else if (frame != nullptr && focus_parent == frame)
            focus_top = "frame";
        else
            focus_top = "other";
    }
    std::string fields = json_text("keys", keys) + json_text("foreground", foreground ? "yes" : "no") +
                         focus_fields(plater) + json_text("focus_top", focus_top) +
                         json_text("imgui_capture", imgui_capture());
    if (foreground)
    {
        std::vector<INPUT> inputs = keystroke_inputs(stroke);
        const UINT sent = ::SendInput(UINT(inputs.size()), inputs.data(), sizeof(INPUT));
        if (sent != inputs.size())
            fields += json_text("error", "SendInput inserted " + std::to_string(sent) + " of " +
                                             std::to_string(inputs.size()) + " key events");
    }
    trace_script(action, fields);
}

void script_refresh(const std::string &action)
{
    MainFrame *frame = wxGetApp().mainframe;
    frame->DoMenuUpdates();
    wxMenuBar *bar = frame->GetMenuBar();
    const int edit = bar != nullptr ? bar->FindMenu(_L("&Edit")) : wxNOT_FOUND;
    if (edit == wxNOT_FOUND)
    {
        trace_script(action, json_text("error", "no Edit menu"));
        return;
    }
    // The key names untranslated, so the gate reads the same names in every language
    const wxMenu *menu = bar->GetMenu(size_t(edit));
    std::vector<wxAcceleratorEntry> accels(menu->GetAccelCount());
    menu->CopyAccels(accels.data());
    std::string keys;
    for (const wxAcceleratorEntry &accel : accels)
    {
        if (!keys.empty())
            keys += ",";
        keys += to_utf8(accel.ToRawString());
    }
    trace_script(action,
                 json_int("edit_accels", static_cast<long long>(accels.size())) + json_text("edit_accel_keys", keys));
}

void script_open_cut(Plater &plater, const std::string &action)
{
    GLCanvas3D *canvas = plater.canvas3D();
    GLGizmosManager &gizmos = canvas->get_gizmos_manager();
    // open_gizmo closes the gizmo it names when that one is already open
    const bool open = gizmos.get_current_type() == GLGizmosManager::Cut || gizmos.open_gizmo(GLGizmosManager::Cut);
    canvas->set_as_dirty();
    std::string fields = json_text("gizmo", gizmo_name(plater));
    if (!open)
        fields += json_text("error", "the Cut gizmo did not open");
    trace_script(action, fields);
}

void script_state(Plater &plater, const std::string &action)
{
    std::string fields = json_text("gizmo", gizmo_name(plater)) +
                         json_text("sidebar_collapsed", plater.is_sidebar_collapsed() ? "yes" : "no");
    wxWindow *focus = wxWindow::FindFocus();
    if (focus != nullptr && focus->IsKindOf(CLASSINFO(wxTextCtrl)))
        fields += json_text("field_text", to_utf8(static_cast<wxTextCtrl *>(focus)->GetValue()));
    trace_script(action, fields);
}

PresetCollection *collection_of(Preset::Type type)
{
    PresetBundle *bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
        return nullptr;
    switch (type)
    {
    case Preset::TYPE_PRINT:
        return &bundle->prints;
    case Preset::TYPE_FILAMENT:
        return &bundle->filaments;
    case Preset::TYPE_PRINTER:
        return &bundle->printers;
    default:
        return nullptr;
    }
}

// "<type>:<text>" of the preset actions; false for an unknown type or no colon
bool type_and_text(const std::string &rest, Preset::Type &type, std::string &text)
{
    const size_t colon = rest.find(':');
    if (colon == std::string::npos || !preset_type_of(rest.substr(0, colon), type))
        return false;
    text = rest.substr(colon + 1);
    return true;
}

void script_filaments(const std::string &action)
{
    const PresetBundle *bundle = wxGetApp().preset_bundle;
    if (bundle == nullptr)
    {
        trace_script(action, json_text("error", "no preset bundle"));
        return;
    }
    std::string names;
    for (const ExtruderFilaments &slot : bundle->extruders_filaments)
    {
        if (!names.empty())
            names += "|";
        names += slot.get_selected_preset_name();
    }
    const auto *tab = dynamic_cast<const TabFilament *>(wxGetApp().get_tab(Preset::TYPE_FILAMENT));
    const long long active = tab != nullptr ? tab->get_active_extruder() : -1;
    trace_script(action, json_text("filaments", names) + json_int("active", active) +
                             json_text("collection", bundle->filaments.get_edited_preset().name));
}

void script_presets(const std::string &action, const std::string &type_name)
{
    Preset::Type type = Preset::TYPE_INVALID;
    PresetCollection *presets = preset_type_of(type_name, type) ? collection_of(type) : nullptr;
    if (presets == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    std::string names;
    for (const Preset &preset : *presets)
    {
        if (!names.empty())
            names += "|";
        names += preset.name;
    }
    trace_script(action, json_text("names", names) + json_text("selected", presets->get_selected_preset_name()) +
                             json_text("edited", presets->get_edited_preset().name));
}

// The rename dialog is built and destroyed without being shown, so it takes no focus and needs no input
void script_rename_check(const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string name;
    if (!type_and_text(rest, type, name) || collection_of(type) == nullptr || wxGetApp().mainframe == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    SavePresetDialog dlg(wxGetApp().mainframe, type, wxString());
    dlg.set_first_item_name_for_test(name);
    trace_script(action, json_text("verdict", dlg.first_item_verdict_for_test()) +
                             json_text("ok_enabled", dlg.enable_ok_btn() ? "yes" : "no") +
                             json_text("info", dlg.first_item_info_for_test()));
}

void script_rename(const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string name;
    Tab *tab = type_and_text(rest, type, name) ? wxGetApp().get_tab(type) : nullptr;
    if (tab == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    trace_script(action, json_text("renamed", tab->rename_selected_preset(name) ? "yes" : "no"));
}

void script_option(const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string key;
    const PresetCollection *presets = type_and_text(rest, type, key) ? collection_of(type) : nullptr;
    if (presets == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    if (presets->get_selected_idx() == size_t(-1))
    {
        trace_script(action, json_text("error", "no preset selected"));
        return;
    }
    const ConfigOption *edited = presets->get_edited_preset().config.option(key);
    const ConfigOption *saved = presets->get_selected_preset().config.option(key);
    if (edited == nullptr || saved == nullptr)
    {
        trace_script(action, json_text("error", "no such option"));
        return;
    }
    trace_script(action, json_text("edited", edited->serialize()) + json_text("saved", saved->serialize()));
}

// The key's serialized value in the type's edited preset, a "#<i>" suffix of a page field's key left out; false when
// the preset does not hold it
bool edited_value(Preset::Type type, const std::string &key, std::string &value)
{
    const PresetCollection *presets = collection_of(type);
    const ConfigOption *option = presets != nullptr
                                     ? presets->get_edited_preset().config.option(key.substr(0, key.find('#')))
                                     : nullptr;
    if (option == nullptr)
        return false;
    value = option->serialize();
    return true;
}

// The edited field and its error when the preset does not hold the key
std::string edited_fields(Preset::Type type, const std::string &key)
{
    std::string value;
    if (!edited_value(type, key, value))
        return json_text("edited", "") + json_text("error", "no such option");
    return json_text("edited", value);
}

// The window of a settings row's control that takes the keyboard focus: a field's inner text control when it shows
// one, else the control itself
wxWindow *focus_window_of(wxWindow *control)
{
    if (auto *input = dynamic_cast<::TextInput *>(control);
        input != nullptr && input->GetTextCtrl() != nullptr && input->GetTextCtrl()->IsShown())
        return input->GetTextCtrl();
    if (auto *spin = dynamic_cast<::SpinInputBase *>(control); spin != nullptr && spin->GetText() != nullptr)
        return spin->GetText();
    return control;
}

// The text a settings row's control shows: a list's painted text, a field's or a spin control's text
std::string setting_control_text(wxWindow *control)
{
    if (auto *combo = dynamic_cast<::ComboBox *>(control))
        return to_utf8(combo->GetLabel());
    if (auto *input = dynamic_cast<::TextInput *>(control))
        return to_utf8(input->GetValue());
    if (auto *spin = dynamic_cast<::SpinInputBase *>(control); spin != nullptr && spin->GetText() != nullptr)
        return to_utf8(spin->GetText()->GetValue());
    if (auto *entry = dynamic_cast<wxTextEntry *>(control))
        return to_utf8(entry->GetValue());
    return to_utf8(control->GetLabel());
}

// focus:setting:<key>[@<n>]: the row of key in the sidebar panel shown on screen (the Printer panel's row of extruder
// n, from 1, with @<n>); the frame brought forward and the focus put on the row's control. Nothing is focused on a
// row that is not shown or not enabled
void script_focus_setting(Plater &plater, const std::string &action, const std::string &spec)
{
    const size_t at = spec.find('@');
    const std::string key = spec.substr(0, at);
    int extruder = -1;
    if (at != std::string::npos)
    {
        int number = 0;
        if (!parse_digits(spec.substr(at + 1), number) || number < 1)
        {
            trace_script(action, json_text("error", "malformed extruder"));
            return;
        }
        extruder = number - 1;
    }
    Sidebar &sidebar = wxGetApp().sidebar();
    if (extruder >= 0)
    {
        // An extruder's row is built for the extruder the Printer panel shows
        if (size_t(extruder) >= sidebar.printer_extruders_count())
        {
            trace_script(action, json_text("error", "no such extruder"));
            return;
        }
        sidebar.select_printer_extruder(size_t(extruder));
    }
    wxWindow *control = nullptr;
    Preset::Type panel = Preset::TYPE_INVALID;
    for (const Preset::Type type : {Preset::TYPE_PRINT, Preset::TYPE_FILAMENT, Preset::TYPE_PRINTER})
    {
        if (extruder >= 0 && type != Preset::TYPE_PRINTER)
            continue;
        wxWindow *found = sidebar.setting_control(type, key, extruder);
        if (found != nullptr && (control == nullptr || (!control->IsShownOnScreen() && found->IsShownOnScreen())))
        {
            control = found;
            panel = type;
        }
    }
    if (control == nullptr)
    {
        trace_script(action, json_text("error", "no such row"));
        return;
    }
    const bool shown = control->IsShownOnScreen();
    const bool enabled = control->IsEnabled();
    std::string fields = json_text("panel", preset_type_name(panel)) + json_text("shown", yes_no(shown)) +
                         json_text("enabled", yes_no(enabled));
    if (!shown || !enabled)
    {
        trace_script(action, fields + focus_fields(plater) + json_text("field_text", setting_control_text(control)) +
                                 json_text("error", !shown ? "not shown" : "disabled"));
        return;
    }
    // Brought forward first, so the frame's activation cannot move the focus after it is set
    const bool foreground = bring_to_front();
    focus_window_of(control)->SetFocus();
    trace_script(action, fields + json_text("foreground", yes_no(foreground)) + focus_fields(plater) +
                             json_text("field_text", setting_control_text(control)));
}

// type:<text>: the frame brought forward, then the text as Unicode key events, a press and a release per UTF-16 unit,
// in one SendInput call to the window that has the focus. Nothing is selected first and no Enter follows. Nothing is
// sent unless this process owns the foreground
void script_type(Plater &plater, const std::string &action, const std::string &text)
{
    const std::wstring units = from_u8(text).ToStdWstring();
    if (units.empty())
    {
        trace_script(action, json_text("text", text) + json_text("error", "no text"));
        return;
    }
    const bool foreground = bring_to_front();
    std::string fields = json_text("text", text) + json_int("units", static_cast<long long>(units.size())) +
                         json_text("foreground", yes_no(foreground)) + focus_fields(plater);
    if (foreground)
    {
        std::vector<INPUT> inputs;
        for (const wchar_t unit : units)
            for (const bool up : {false, true})
            {
                INPUT input = {};
                input.type = INPUT_KEYBOARD;
                input.ki.wScan = WORD(unit);
                input.ki.dwFlags = KEYEVENTF_UNICODE | (up ? KEYEVENTF_KEYUP : 0);
                inputs.push_back(input);
            }
        const UINT sent = ::SendInput(UINT(inputs.size()), inputs.data(), sizeof(INPUT));
        if (sent != inputs.size())
            fields += json_text("error", "SendInput inserted " + std::to_string(sent) + " of " +
                                             std::to_string(inputs.size()) + " key events");
    }
    trace_script(action, fields);
}

// The first object's item in the object list, invalid when the list holds none
wxDataViewItem first_object_item(ObjectList &list)
{
    return list.GetModel()->IsEmpty() ? wxDataViewItem() : list.GetModel()->GetItemById(0);
}

// The item selected as a click on it selects it; the selected field says whether the list then holds it as its
// selection
void select_list_item(ObjectList &list, const std::string &action, const wxDataViewItem &item)
{
    list.select_item(item);
    trace_script(action, json_text("selected", yes_no(list.GetSelection() == item)));
}

// select:range:<n>: the first object's n-th height range, from 1 in the order of its ranges, selected through its row
void script_select_range(Plater &plater, const std::string &action, const std::string &number_text)
{
    ObjectList &list = *wxGetApp().obj_list();
    int number = 0;
    if (plater.model().objects.empty() || !first_object_item(list).IsOk())
    {
        trace_script(action, json_text("selected", "no") + json_text("error", "no object"));
        return;
    }
    const t_layer_config_ranges &ranges = plater.model().objects.front()->layer_config_ranges;
    if (!parse_digits(number_text, number) || number < 1 || size_t(number) > ranges.size())
    {
        trace_script(action, json_text("selected", "no") + json_text("error", "no such range"));
        return;
    }
    const wxDataViewItem item = list.GetModel()->GetItemByLayerRange(0, std::next(ranges.begin(), number - 1)->first);
    if (!item.IsOk())
    {
        trace_script(action, json_text("selected", "no") + json_text("error", "range not listed"));
        return;
    }
    select_list_item(list, action, item);
}

// select:layers: the first object's "Layers" item selected
void script_select_layers(const std::string &action)
{
    ObjectList &list = *wxGetApp().obj_list();
    const wxDataViewItem object = first_object_item(list);
    const wxDataViewItem layers = object.IsOk() ? list.GetModel()->GetLayerRootItem(object) : wxDataViewItem();
    if (!layers.IsOk())
    {
        trace_script(action,
                     json_text("selected", "no") + json_text("error", object.IsOk() ? "no Layers item" : "no object"));
        return;
    }
    select_list_item(list, action, layers);
}

// ranges: the first object's height ranges in the model and in the list. ranges and listed count them; extruders,
// heights and object_extruder are the serialized keys, "-" for a missing one; shown is each listed row's extruder text
// as the list shows it. extruders, heights and shown are joined by |
void script_ranges(Plater &plater, const std::string &action)
{
    ObjectList &list = *wxGetApp().obj_list();
    if (plater.model().objects.empty())
    {
        trace_script(action, json_text("error", "no object"));
        return;
    }
    const ModelObject &object = *plater.model().objects.front();
    const auto serialized = [](const ModelConfig &config, const char *key)
    {
        const ConfigOption *option = config.option(key);
        return option != nullptr ? option->serialize() : std::string("-");
    };
    std::string extruders, heights;
    for (const auto &entry : object.layer_config_ranges)
    {
        extruders += (extruders.empty() ? "" : "|") + serialized(entry.second, "extruder");
        heights += (heights.empty() ? "" : "|") + serialized(entry.second, "layer_height");
    }
    const wxDataViewItem object_item = first_object_item(list);
    const wxDataViewItem layers = object_item.IsOk() ? list.GetModel()->GetLayerRootItem(object_item)
                                                     : wxDataViewItem();
    wxDataViewItemArray rows;
    if (layers.IsOk())
        list.GetModel()->GetChildren(layers, rows);
    std::string shown;
    for (size_t i = 0; i < rows.size(); ++i)
        shown += (i == 0 ? "" : "|") + to_utf8(list.GetModel()->GetExtruder(rows[i]));
    trace_script(action, json_int("ranges", static_cast<long long>(object.layer_config_ranges.size())) +
                             json_int("listed", static_cast<long long>(rows.size())) +
                             json_text("extruders", extruders) + json_text("heights", heights) +
                             json_text("object_extruder", serialized(object.config, "extruder")) +
                             json_text("shown", shown));
}

// range_height:<mm>: the layer height editor's commit for the selected height range, or for the only range of the
// object whose "Layers" item is selected (stored: what the commit returned)
void script_range_height(Plater &plater, const std::string &action, const std::string &height_text)
{
    std::istringstream stream(height_text);
    stream.imbue(std::locale::classic());
    double height = 0.0;
    if (!(stream >> height) || !(stream >> std::ws).eof())
    {
        trace_script(action, json_text("stored", "no") + json_text("error", "malformed height"));
        return;
    }
    ObjectList &list = *wxGetApp().obj_list();
    ObjectDataViewModel &model = *list.GetModel();
    const wxDataViewItem item = list.GetSelection();
    const int obj_idx = item.IsOk() ? model.GetObjectIdByItem(item) : -1;
    if (obj_idx < 0 || size_t(obj_idx) >= plater.model().objects.size())
    {
        trace_script(action, json_text("stored", "no") + json_text("error", "no height range selected"));
        return;
    }
    const t_layer_config_ranges &ranges = plater.model().objects[size_t(obj_idx)]->layer_config_ranges;
    t_layer_height_range range;
    if (model.GetItemType(item) == itLayer)
        range = model.GetLayerRangeByItem(item);
    else if (model.GetItemType(item) == itLayerRoot && ranges.size() == 1)
        range = ranges.begin()->first;
    else
    {
        trace_script(action,
                     json_text("stored", "no") + json_text("error", model.GetItemType(item) == itLayerRoot
                                                                        ? "Layers is selected and the object has " +
                                                                              std::to_string(ranges.size()) + " ranges"
                                                                        : "no height range selected"));
        return;
    }
    trace_script(action, json_text("stored", yes_no(list.edit_layer_range(range, height))));
}

// setting:<type>:<key>: value is the text a one-line field edits (config_text_value) in the type's edited preset;
// entries the option's list size, 1 for an option that is no list
void script_setting(const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string key;
    const PresetCollection *presets = type_and_text(rest, type, key) ? collection_of(type) : nullptr;
    if (presets == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    const DynamicPrintConfig &config = presets->get_edited_preset().config;
    const ConfigOption *option = config.option(key);
    if (option == nullptr)
    {
        trace_script(action, json_text("error", "no such option"));
        return;
    }
    const auto *list = dynamic_cast<const ConfigOptionVectorBase *>(option);
    trace_script(action, json_text("value", config_text_value(config, key)) +
                             json_int("entries", list != nullptr ? static_cast<long long>(list->size()) : 1));
}

// undo:setting:<type>:<key>: the row's undo mark clicked, in the panel of that type (clicked: the call was made; a row
// with an undo handler of its own reverts nothing through it)
void script_undo_setting(const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string key;
    if (!type_and_text(rest, type, key) || collection_of(type) == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    Sidebar &sidebar = wxGetApp().sidebar();
    if (sidebar.setting_control(type, key) == nullptr)
    {
        trace_script(action, json_text("error", "no such row"));
        return;
    }
    sidebar.click_setting_undo(type, key);
    trace_script(action, json_text("clicked", "yes") + edited_fields(type, key));
}

// tick:setting:<key>:<0|1>: the Filament panel row's tick box set as a click sets it, the focus left where it is
void script_tick_setting(const std::string &action, const std::string &rest)
{
    const size_t colon = rest.rfind(':');
    const std::string value = colon == std::string::npos ? std::string() : rest.substr(colon + 1);
    if (colon == std::string::npos || colon == 0 || (value != "0" && value != "1"))
    {
        trace_script(action, json_text("error", "malformed tick"));
        return;
    }
    const std::string key = rest.substr(0, colon);
    Sidebar &sidebar = wxGetApp().sidebar();
    if (sidebar.setting_control(Preset::TYPE_FILAMENT, key) == nullptr)
    {
        trace_script(action, json_text("error", "no such row"));
        return;
    }
    sidebar.set_setting_ticked(key, value == "1");
    trace_script(action, json_int("value", value == "1" ? 1 : 0) + edited_fields(Preset::TYPE_FILAMENT, key));
}

// A Settings page's field of key on the tab's shown page: by its id, else, for a key without "#<i>", its first element
Field *page_field(const Tab &tab, const std::string &key)
{
    Field *field = tab.get_field(key);
    if (field == nullptr && key.find('#') == std::string::npos)
        field = tab.get_field(key, 0);
    return field;
}

// The text field's, the list field's or the spin field's control, null for a field of another class
wxWindow *page_field_control(Field *field, std::string &field_class)
{
    if (auto *text = dynamic_cast<TextCtrl *>(field); text != nullptr && dynamic_cast<::TextInput *>(text->window))
    {
        field_class = "TextCtrl";
        return text->window;
    }
    if (auto *choice = dynamic_cast<Choice *>(field); choice != nullptr && dynamic_cast<::ComboBox *>(choice->window))
    {
        field_class = "Choice";
        return choice->window;
    }
    auto *spin = dynamic_cast<SpinCtrl *>(field);
    if (auto *input = spin != nullptr ? dynamic_cast<::SpinInput *>(spin->window) : nullptr;
        input != nullptr && input->GetText() != nullptr)
    {
        field_class = "SpinCtrl";
        return spin->window;
    }
    field_class = field != nullptr ? typeid(*field).name() : "";
    return nullptr;
}

// page:<type>:<key>=<text>: the text put into the field of key on the tab's shown page (a text field or a list field
// that takes typed text), as typing leaves it, then the field's own commit, the one its focus loss and Enter run. A
// spin field takes the text in its spinner's text control, then that control's Enter event is processed, which runs
// the commit its Enter and its focus loss run. A closed list (an enum's) has the item whose label is the text picked
// through its list's own event, as a click picks it; with no such item nothing is set and the line's error reads
// "no such item". page:<type>:<key> sets nothing. Both trace shown (the text the field then shows) and edited; a
// spin field whose key the preset does not hold (a page's own field, as the printer's extruder count) traces edited
// empty with option no instead of an error. Nothing is set in a field that is not shown or not enabled
void script_page_field(const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string spec;
    Tab *tab = type_and_text(rest, type, spec) ? wxGetApp().get_tab(type) : nullptr;
    if (tab == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    const size_t equals = spec.find('=');
    const std::string key = spec.substr(0, equals);
    std::string field_class;
    Field *field = page_field(*tab, key);
    wxWindow *control = page_field_control(field, field_class);
    std::string fields = json_text("key", key) + json_text("field", field_class);
    if (field == nullptr || control == nullptr)
    {
        trace_script(action, fields + json_text("error",
                                                field == nullptr ? "no such field" : "not a text, list or spin field"));
        return;
    }
    // A spin field may be a page's own field that no preset holds: its line says so instead of an error
    std::string ignored;
    const bool spin_without_option = dynamic_cast<SpinCtrl *>(field) != nullptr && !edited_value(type, key, ignored);
    auto edited_of = [&]()
    {
        return spin_without_option ? json_text("edited", "") + json_text("option", "no") : edited_fields(type, key);
    };
    fields += json_text("field_shown", yes_no(control->IsShownOnScreen())) +
              json_text("field_enabled", yes_no(control->IsEnabled()));
    if (equals != std::string::npos)
    {
        if (!control->IsShownOnScreen() || !control->IsEnabled())
        {
            trace_script(action, fields + json_text("shown", setting_control_text(control)) + edited_of() +
                                     json_text("error", !control->IsShownOnScreen() ? "not shown" : "disabled"));
            return;
        }
        const wxString text = from_u8(spec.substr(equals + 1));
        if (auto *text_field = dynamic_cast<TextCtrl *>(field))
        {
            dynamic_cast<::TextInput *>(control)->SetValue(text);
            text_field->propagate_value();
        }
        else if (dynamic_cast<SpinCtrl *>(field) != nullptr)
        {
            // As typing leaves the spinner's text, then its Enter: the spinner's own handler commits it
            wxTextCtrl *spin_text = dynamic_cast<::SpinInput *>(control)->GetText();
            spin_text->SetValue(text);
            wxCommandEvent enter(wxEVT_TEXT_ENTER, spin_text->GetId());
            enter.SetEventObject(spin_text);
            enter.SetString(text);
            spin_text->GetEventHandler()->ProcessEvent(enter);
        }
        else if (const auto option_type = field->m_opt.type;
                 option_type == Luminary::coEnum || option_type == Luminary::coEnums)
        {
            // A closed list takes no typed text and its commit reads the selected item: the item whose label is the
            // text is picked as a click in the open list picks it, its list's event handled at once as the list
            // handles it, so the field's own change runs before the line is written
            auto *combo = dynamic_cast<::ComboBox *>(control);
            int index = -1;
            for (unsigned int n = 0; n < combo->GetCount() && index < 0; ++n)
                if (combo->GetString(n) == text)
                    index = int(n);
            if (index < 0)
            {
                trace_script(action, fields + json_text("shown", setting_control_text(control)) + edited_of() +
                                         json_text("error", "no such item"));
                return;
            }
            DropDown &list = combo->GetDropDown();
            wxCommandEvent pick(wxEVT_COMBOBOX, list.GetId());
            pick.SetEventObject(&list);
            pick.SetInt(index);
            pick.SetString(combo->GetString(unsigned(index)));
            list.GetEventHandler()->ProcessEvent(pick);
        }
        else
        {
            // As the combo's focus loss leaves typed text: its list's selection follows the text
            dynamic_cast<::ComboBox *>(control)->SetValue(text);
            dynamic_cast<Choice *>(field)->propagate_value();
        }
        fields += json_text("set", "yes");
        // Looked up again: the commit may rebuild the page
        field = page_field(*tab, key);
        control = page_field_control(field, field_class);
    }
    trace_script(action, fields +
                             json_text("shown", control != nullptr ? setting_control_text(control) : std::string()) +
                             edited_of());
}

// focus:page:<type>:<key>: the frame brought forward and the focus put on the field of key on the tab's shown page, a
// spin field's in its spinner's text control, as a click into the field puts it there; nothing is set. Nothing is
// focused on a field that is not shown or not enabled
void script_focus_page(Plater &plater, const std::string &action, const std::string &rest)
{
    Preset::Type type = Preset::TYPE_INVALID;
    std::string key;
    Tab *tab = type_and_text(rest, type, key) ? wxGetApp().get_tab(type) : nullptr;
    if (tab == nullptr)
    {
        trace_script(action, json_text("error", "unknown type"));
        return;
    }
    std::string field_class;
    Field *field = page_field(*tab, key);
    wxWindow *control = page_field_control(field, field_class);
    std::string fields = json_text("key", key) + json_text("field", field_class);
    if (field == nullptr || control == nullptr)
    {
        trace_script(action, fields + json_text("error",
                                                field == nullptr ? "no such field" : "not a text, list or spin field"));
        return;
    }
    const bool shown = control->IsShownOnScreen();
    const bool enabled = control->IsEnabled();
    fields += json_text("field_shown", yes_no(shown)) + json_text("field_enabled", yes_no(enabled));
    if (!shown || !enabled)
    {
        trace_script(action, fields + focus_fields(plater) + json_text("error", !shown ? "not shown" : "disabled"));
        return;
    }
    // Brought forward first, so the frame's activation cannot move the focus after it is set
    const bool foreground = bring_to_front();
    focus_window_of(control)->SetFocus();
    trace_script(action, fields + json_text("foreground", yes_no(foreground)) + focus_fields(plater));
}

// override:<key>=<text>: with the override panel open, the row of key ticked, the text put into its field and
// committed (set); stored is the first object's own value of key, serialized, "-" when it holds none
void script_override(Plater &plater, const std::string &action, const std::string &rest)
{
    const size_t equals = rest.find('=');
    if (equals == std::string::npos || equals == 0)
    {
        trace_script(action, json_text("error", "malformed assignment"));
        return;
    }
    const std::string key = rest.substr(0, equals);
    ObjectSettings *panel = wxGetApp().obj_settings();
    if (panel == nullptr || !panel->is_open())
    {
        trace_script(action, json_text("key", key) + json_text("error", "no override panel open"));
        return;
    }
    const bool set = panel->set_override_for_test(key, rest.substr(equals + 1));
    std::string stored = "-";
    if (!plater.model().objects.empty())
        if (const ConfigOption *option = plater.model().objects.front()->config.option(key))
            stored = option->serialize();
    std::string fields = json_text("key", key) + json_text("set", yes_no(set)) + json_text("stored", stored);
    if (!set)
        fields += json_text("error", "row missing, hidden, disabled or not a text field");
    trace_script(action, fields);
}

// import_orca:<file>: the import runs from a queued call, because its windows are modal and the script's later steps
// run from inside their loops; a second line says when it has returned
void script_import_orca(const std::string &action, const std::string &file)
{
    if (file.empty())
    {
        trace_script(action, json_text("error", "no file"));
        return;
    }
    trace_script(action, json_text("file", file) + json_text("exists", yes_no(wxFileExists(from_u8(file)))) +
                             json_text("delivery", "queued"));
    wxGetApp().CallAfter(
        [action, file]()
        {
            if (wxGetApp().mainframe == nullptr)
            {
                trace_script(action, json_text("error", "no main frame"));
                return;
            }
            import_orca_bundle_file(wxGetApp().mainframe, from_u8(file));
            trace_script(action, json_text("returned", "yes"));
        });
}

// A field whose value is already JSON (an array or an object)
std::string json_raw(const char *name, const std::string &value)
{
    return std::string(", \"") + name + "\": " + value;
}

std::string json_string(const std::string &value)
{
    return "\"" + json_escape(value) + "\"";
}

// The text shown inside a window: its shown html pages as text, static texts and read-only text fields, joined by
// spaces, other top-level windows left out
std::string shown_text(wxWindow *window)
{
    std::string text;
    for (wxWindow *child : window->GetChildren())
    {
        if (!child->IsShown() || child->IsTopLevel())
            continue;
        std::string piece;
        if (auto *html = dynamic_cast<wxHtmlWindow *>(child))
            piece = to_utf8(html->ToText());
        else if (auto *label = dynamic_cast<wxStaticText *>(child))
            piece = to_utf8(label->GetLabel());
        else if (auto *field = dynamic_cast<wxTextCtrl *>(child); field != nullptr && !field->IsEditable())
            piece = to_utf8(field->GetValue());
        if (!piece.empty())
            text += (text.empty() ? "" : " ") + piece;
        if (const std::string inner = shown_text(child); !inner.empty())
            text += (text.empty() ? "" : " ") + inner;
    }
    return text;
}

// A ui step as written after "ui:": <verb>[:<arg>]...[@<dialog>], <dialog> being
// <kind>[=<title part>][~<text part>]
struct UiStep
{
    std::string verb;
    std::vector<std::string> args;
    bool has_dialog = false;
    std::string kind;
    std::string title_part;
    std::string text_part;
};

UiStep parse_ui_step(const std::string &rest)
{
    UiStep step;
    const size_t at = rest.find('@');
    const std::vector<std::string> parts = split_at(rest.substr(0, at), ':');
    step.verb = parts.front();
    step.args.assign(parts.begin() + 1, parts.end());
    if (at == std::string::npos)
        return step;
    step.has_dialog = true;
    const std::string dialog = rest.substr(at + 1);
    const size_t equals = dialog.find('=');
    const size_t tilde = dialog.find('~');
    step.kind = dialog.substr(0, std::min(equals, tilde));
    // Each part runs to the other part's mark or to the end
    if (equals != std::string::npos)
        step.title_part = dialog.substr(equals + 1, tilde > equals ? tilde - equals - 1 : std::string::npos);
    if (tilde != std::string::npos)
        step.text_part = dialog.substr(tilde + 1, equals > tilde ? equals - tilde - 1 : std::string::npos);
    return step;
}

// The top modal dialog: the last top-level window that is a shown modal dialog, null when there is none
wxDialog *top_modal_dialog()
{
    wxDialog *top = nullptr;
    for (wxWindow *window : wxTopLevelWindows)
        if (auto *dialog = dynamic_cast<wxDialog *>(window);
            dialog != nullptr && dialog->IsShown() && dialog->IsModal())
            top = dialog;
    return top;
}

// Every window under `root` in depth-first order, root left out, other top-level windows and what they hold left out
std::vector<wxWindow *> descendants(wxWindow *root)
{
    std::vector<wxWindow *> windows;
    for (wxWindow *child : root->GetChildren())
    {
        if (child->IsTopLevel())
            continue;
        windows.push_back(child);
        const std::vector<wxWindow *> inner = descendants(child);
        windows.insert(windows.end(), inner.begin(), inner.end());
    }
    return windows;
}

// The window named `name` under `root`: the first one shown on screen, else the first one
wxWindow *find_named(wxWindow *root, const wxString &name)
{
    wxWindow *first = nullptr;
    for (wxWindow *window : descendants(root))
        if (window->GetName() == name)
        {
            if (window->IsShownOnScreen())
                return window;
            if (first == nullptr)
                first = window;
        }
    return first;
}

// What a control shows: a text field's text, the text a combo paints, a box's value (1 or 0), else its label
std::string control_text(wxWindow *window)
{
    if (auto *entry = dynamic_cast<wxTextEntry *>(window))
        return to_utf8(entry->GetValue());
    if (auto *combo = dynamic_cast<::ComboBox *>(window))
        return to_utf8(combo->GetLabel());
    if (auto *box = dynamic_cast<wxCheckBox *>(window))
        return box->GetValue() ? "1" : "0";
    return to_utf8(window->GetLabel());
}

std::string class_name(wxWindow *window)
{
    return to_utf8(wxString(window->GetClassInfo()->GetClassName()));
}

// An item of the application's combo: a preset, a physical printer or a label (a separator or an action) of a preset
// dropdown, or an item of any other combo
std::string item_kind(::ComboBox *combo, unsigned int n)
{
    if (dynamic_cast<PresetComboBox *>(combo) == nullptr)
        return "item";
    if (!combo->HasClientUntypedData())
        return "preset";
    const auto marker = reinterpret_cast<size_t>(combo->GetClientData(n));
    if (marker == size_t(PresetComboBox::LABEL_ITEM_PHYSICAL_PRINTER))
        return "physical printer";
    if (marker >= size_t(PresetComboBox::LABEL_ITEM_DISABLED) && marker < size_t(PresetComboBox::LABEL_ITEM_MAX))
        return "label";
    return "preset";
}

// The combo's items as a JSON array of {"text", "kind"}
std::string combo_items(::ComboBox *combo)
{
    std::string items;
    for (unsigned int n = 0; n < combo->GetCount(); ++n)
        items += std::string(items.empty() ? "" : ", ") + "{\"text\": " + json_string(to_utf8(combo->GetString(n))) +
                 ", \"kind\": " + json_string(item_kind(combo, n)) + "}";
    return "[" + items + "]";
}

// Every window named door.* under `root` as a JSON array of {"name", "class", "text", "shown", "enabled"}
std::string named_controls(wxWindow *root)
{
    std::string controls;
    for (wxWindow *window : descendants(root))
        if (to_utf8(window->GetName()).compare(0, 5, "door.") == 0)
            controls += std::string(controls.empty() ? "" : ", ") +
                        "{\"name\": " + json_string(to_utf8(window->GetName())) +
                        ", \"class\": " + json_string(class_name(window)) +
                        ", \"text\": " + json_string(control_text(window)) +
                        ", \"shown\": " + json_string(yes_no(window->IsShownOnScreen())) +
                        ", \"enabled\": " + json_string(yes_no(window->IsEnabled())) + "}";
    return "[" + controls + "]";
}

// The fields every ui line carries, in this order, then the verb's own and an error when there is one
struct UiLine
{
    bool found = false;
    bool shown = false;
    bool enabled = false;
    bool sent = false;
    std::string refused;
    std::string top = "none";
    std::string top_title;
    std::string target_class;
    std::string target_type;
    std::string target_label;
    std::string own;
    std::string error;

    void describe(wxWindow *target)
    {
        found = true;
        target_class = class_name(target);
        target_type = typeid(*target).name();
        target_label = label_or_tooltip(target);
        shown = target->IsShownOnScreen();
        enabled = target->IsEnabled();
    }

    std::string fields() const
    {
        std::string text = json_text("found", yes_no(found)) + json_text("shown", yes_no(shown)) +
                           json_text("enabled", yes_no(enabled)) + json_text("sent", yes_no(sent)) +
                           json_text("refused", refused) + json_text("top", top) + json_text("top_title", top_title) +
                           json_text("target_class", target_class) + json_text("target_type", target_type) +
                           json_text("target_label", target_label) + own;
        if (!error.empty())
            text += json_text("error", error);
        return text;
    }
};

// Where a ui step looks names up
struct UiScope
{
    wxDialog *top = nullptr;
    // The dialog @<dialog> named, null without one and for @none
    wxDialog *dialog = nullptr;
    std::vector<wxWindow *> roots;
};

void add_frame_roots(UiScope &scope)
{
    if (MainFrame *frame = wxGetApp().mainframe)
    {
        scope.roots.push_back(frame);
        if (frame->is_dlg_layout())
            scope.roots.push_back(&frame->m_settings_dialog);
    }
}

// With @<dialog> the top modal dialog must be of that kind and hold its title part (and its text part in what it
// shows), and names are looked up inside it; @none passes only with no modal dialog shown. Without @ names are looked
// up in the main frame and the settings window, and a shown modal dialog refuses the step. False with the refusal
bool resolve_scope(const UiStep &step, UiScope &scope, UiLine &line)
{
    scope.top = top_modal_dialog();
    if (scope.top != nullptr)
    {
        line.top = dialog_kind(scope.top);
        line.top_title = to_utf8(scope.top->GetTitle());
    }
    if (!step.has_dialog)
    {
        if (scope.top != nullptr)
        {
            line.refused = "blocked_by_dialog";
            return false;
        }
        add_frame_roots(scope);
        return true;
    }
    if (step.kind != "save" && step.kind != "unsaved" && step.kind != "msg" && step.kind != "dlg" &&
        step.kind != "none")
    {
        line.refused = "wrong_dialog";
        line.error = "unknown dialog kind " + step.kind;
        return false;
    }
    if (step.kind == "none")
    {
        if (scope.top != nullptr)
        {
            line.refused = "wrong_dialog";
            return false;
        }
        add_frame_roots(scope);
        return true;
    }
    if (scope.top == nullptr || line.top != step.kind || line.top_title.find(step.title_part) == std::string::npos ||
        (!step.text_part.empty() && shown_text(scope.top).find(step.text_part) == std::string::npos))
    {
        line.refused = "wrong_dialog";
        return false;
    }
    scope.dialog = scope.top;
    scope.roots.push_back(scope.top);
    return true;
}

// A window name, or id.ok, id.cancel, id.yes, id.no, id.apply or id.close inside the dialog @<dialog> named
wxWindow *find_target(const UiScope &scope, const std::string &target, UiLine &line)
{
    if (target.compare(0, 3, "id.") == 0)
    {
        static const std::map<std::string, int> ids{{"id.ok", wxID_OK},       {"id.cancel", wxID_CANCEL},
                                                    {"id.yes", wxID_YES},     {"id.no", wxID_NO},
                                                    {"id.apply", wxID_APPLY}, {"id.close", wxID_CLOSE}};
        const auto it = ids.find(target);
        if (it == ids.end())
            line.error = "unknown id " + target;
        else if (scope.dialog == nullptr)
            line.error = "an id needs @<dialog>";
        else
            return scope.dialog->FindWindow(it->second);
        return nullptr;
    }
    for (wxWindow *root : scope.roots)
        if (wxWindow *window = find_named(root, from_u8(target)))
            return window;
    return nullptr;
}

// The target described and gated: nothing is sent to a control that is not shown on screen or not enabled
bool gate_target(wxWindow *target, UiLine &line)
{
    if (target == nullptr)
    {
        line.refused = "not_found";
        return false;
    }
    line.describe(target);
    if (!line.shown)
        line.refused = "not_shown";
    else if (!line.enabled)
        line.refused = "disabled";
    return line.refused.empty();
}

// press: the focus moved to the button as a click moves it, so a field being edited commits, then the button's own
// event queued to it. When that commit destroys the button (an extruder row removed with it), the press is refused
// target_gone with focus_moved target_destroyed: nothing is queued and the button is not read again
void ui_press(wxWindow *target, UiLine &line)
{
    auto *button = dynamic_cast<wxButton *>(target);
    if (button == nullptr)
    {
        line.refused = "class";
        return;
    }
    std::string focus = "not_accepted";
    if (button->AcceptsFocus())
    {
        // Tracks the button across the focus move, whose commit may delete it
        wxWeakRef<wxButton> alive(button);
        button->SetFocus();
        if (!alive)
        {
            line.refused = "target_gone";
            line.own = json_text("focus_moved", "target_destroyed");
            return;
        }
        focus = yes_no(wxWindow::FindFocus() == button);
    }
    auto *event = new wxCommandEvent(wxEVT_BUTTON, button->GetId());
    event->SetEventObject(button);
    wxQueueEvent(button->GetEventHandler(), event);
    line.sent = true;
    line.own = json_text("focus_moved", focus) + json_text("delivery", "queued");
}

// Item texts compare as painted, the modified suffix left out on both sides
bool same_item(const wxString &painted, const std::string &text)
{
    return Preset::remove_suffix_modified(to_utf8(painted)) == Preset::remove_suffix_modified(text);
}

// pick: the application's combo gets the event a click in its open list sends, queued to the list, so the combo's
// own binding selects the item and forwards it; a native choice or combo box has the item selected and its own
// selection event queued (a combo box's text event after it). The list is never opened
void ui_pick(wxWindow *target, const std::string &text, UiLine &line)
{
    if (auto *combo = dynamic_cast<::ComboBox *>(target))
    {
        int index = -1;
        std::string texts;
        for (unsigned int n = 0; n < combo->GetCount(); ++n)
        {
            texts += (n == 0 ? "" : "|") + to_utf8(combo->GetString(n));
            if (index < 0 && same_item(combo->GetString(n), text))
                index = int(n);
        }
        line.own = json_int("items", combo->GetCount()) + json_text("item_texts", texts) + json_text("native", "no");
        if (index < 0)
        {
            line.refused = "no_item";
            return;
        }
        DropDown &list = combo->GetDropDown();
        auto *event = new wxCommandEvent(wxEVT_COMBOBOX, list.GetId());
        event->SetEventObject(&list);
        event->SetInt(index);
        event->SetString(combo->GetString(unsigned(index)));
        wxQueueEvent(list.GetEventHandler(), event);
        line.sent = true;
        line.own += json_int("index", index) + json_text("item_kind", item_kind(combo, unsigned(index))) +
                    json_text("delivery", "queued");
        return;
    }
    auto *native_combo = dynamic_cast<wxComboBox *>(target);
    auto *choice = native_combo == nullptr ? dynamic_cast<wxChoice *>(target) : nullptr;
    wxItemContainer *items = native_combo != nullptr ? static_cast<wxItemContainer *>(native_combo)
                                                     : static_cast<wxItemContainer *>(choice);
    if (items == nullptr)
    {
        line.refused = "class";
        return;
    }
    int index = -1;
    std::string texts;
    for (unsigned int n = 0; n < items->GetCount(); ++n)
    {
        texts += (n == 0 ? "" : "|") + to_utf8(items->GetString(n));
        if (index < 0 && same_item(items->GetString(n), text))
            index = int(n);
    }
    line.own = json_int("items", items->GetCount()) + json_text("item_texts", texts) + json_text("native", "yes");
    if (index < 0)
    {
        line.refused = "no_item";
        return;
    }
    items->SetSelection(index);
    const wxString item = items->GetString(unsigned(index));
    auto *selected = new wxCommandEvent(native_combo != nullptr ? wxEVT_COMBOBOX : wxEVT_CHOICE, target->GetId());
    selected->SetEventObject(target);
    selected->SetInt(index);
    selected->SetString(item);
    if (items->HasClientObjectData())
        selected->SetClientObject(items->GetClientObject(unsigned(index)));
    else if (items->HasClientUntypedData())
        selected->SetClientData(items->GetClientData(unsigned(index)));
    wxQueueEvent(target->GetEventHandler(), selected);
    if (native_combo != nullptr)
    {
        auto *changed = new wxCommandEvent(wxEVT_TEXT, target->GetId());
        changed->SetEventObject(target);
        changed->SetInt(index);
        changed->SetString(item);
        wxQueueEvent(target->GetEventHandler(), changed);
    }
    line.sent = true;
    line.own += json_int("index", index) + json_text("item_kind", "item") + json_text("delivery", "queued");
}

// The events a direct verb raised on its target, counted by a handler bound for the verb's call only
int s_direct_events = 0;

void count_text_event(wxCommandEvent &event)
{
    ++s_direct_events;
    event.Skip();
}

void count_value_event(wxDataViewEvent &event)
{
    ++s_direct_events;
    event.Skip();
}

// set: the whole text replaced with SetValue, which raises the text event typing raises
void ui_set(wxWindow *target, const std::string &text, UiLine &line)
{
    auto *entry = dynamic_cast<wxTextEntry *>(target);
    if (entry == nullptr)
    {
        line.refused = "class";
        return;
    }
    s_direct_events = 0;
    target->Bind(wxEVT_TEXT, &count_text_event);
    entry->SetValue(from_u8(text));
    target->Unbind(wxEVT_TEXT, &count_text_event);
    line.sent = true;
    line.own = json_text("text_after", to_utf8(entry->GetValue())) + json_int("text_events", s_direct_events) +
               json_text("delivery", "direct");
}

// The unsaved-changes tree's rows as <type>/<full key>=<1|0> and its upper nodes as <node>=<1|0>, each joined by |
std::string tree_fields(DiffViewCtrl &tree)
{
    std::string rows, nodes;
    for (const DiffViewCtrl::RowForTest &row : tree.rows_for_test())
        rows += (rows.empty() ? "" : "|") + preset_type_name(row.type) + "/" + row.key + "=" + (row.ticked ? "1" : "0");
    for (const auto &[node, ticked] : tree.upper_nodes_for_test())
        nodes += (nodes.empty() ? "" : "|") + node + "=" + (ticked ? "1" : "0");
    return json_text("rows", rows) + json_text("nodes", nodes);
}

// tick: a row's box set through the model's ChangeValue, the call a click on the box makes, so the tree's
// value-changed event follows
void ui_tick(const UiScope &scope, const std::string &node, bool value, UiLine &line)
{
    wxWindow *target = find_named(scope.dialog, "door.dlg.unsaved.tree");
    if (!gate_target(target, line))
        return;
    auto *tree = dynamic_cast<DiffViewCtrl *>(target);
    if (tree == nullptr)
    {
        line.refused = "class";
        return;
    }
    s_direct_events = 0;
    tree->Bind(wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, &count_value_event);
    const bool ticked = tree->tick_node_for_test(node, value);
    tree->Unbind(wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, &count_value_event);
    line.own = json_text("node", node) + json_int("value", value ? 1 : 0);
    if (!ticked)
    {
        line.refused = "no_item";
        return;
    }
    line.sent = true;
    line.own += json_int("value_events", s_direct_events) + tree_fields(*tree) + json_text("delivery", "direct");
}

// The main frame's own state beside a dialog read: frame_shown its IsShown(), frame_enabled the native enabled state
// of its window, which a native dialog clears without wx's flag following
std::string frame_state_fields()
{
    MainFrame *frame = wxGetApp().mainframe;
    const bool shown = frame != nullptr && frame->IsShown();
    const bool enabled = frame != nullptr && ::IsWindowEnabled((HWND) frame->GetHWND()) != FALSE;
    return json_text("frame_shown", yes_no(shown)) + json_text("frame_enabled", yes_no(enabled));
}

// read of the top modal dialog: what it shows, its buttons and its named controls, and per kind the form's items,
// the OK button and the physical printer part (save), or the tree and the remember box (unsaved). Both paths, a
// dialog shown or none, carry the main frame's state
void ui_read_dialog(const UiScope &scope, UiLine &line)
{
    line.found = true;
    wxDialog *dialog = scope.top;
    if (dialog == nullptr)
    {
        line.own = json_text("top_class", "") + frame_state_fields();
        return;
    }
    line.describe(dialog);
    std::string buttons;
    for (wxWindow *window : descendants(dialog))
        if (auto *button = dynamic_cast<wxButton *>(window))
            buttons += std::string(buttons.empty() ? "" : ", ") +
                       "{\"name\": " + json_string(to_utf8(button->GetName())) +
                       ", \"id\": " + std::to_string(button->GetId()) +
                       ", \"id_name\": " + json_string(id_name(button->GetId())) +
                       ", \"label\": " + json_string(label_or_tooltip(button)) +
                       ", \"shown\": " + json_string(yes_no(button->IsShownOnScreen())) +
                       ", \"enabled\": " + json_string(yes_no(button->IsEnabled())) + "}";
    line.own = json_text("top_class", typeid(*dialog).name()) + frame_state_fields() +
               json_text("text", shown_text(dialog)) + json_raw("buttons", "[" + buttons + "]") +
               json_raw("controls", named_controls(dialog));
    if (auto *save = dynamic_cast<SavePresetDialog *>(dialog))
    {
        std::string items;
        for (const SavePresetDialog::ItemForTest &item : save->items_for_test())
            items += std::string(items.empty() ? "" : ", ") + "{\"type\": " + json_string(item.type) +
                     ", \"text\": " + json_string(item.text) + ", \"verdict\": " + json_string(item.verdict) +
                     ", \"info\": " + json_string(item.info) + "}";
        wxWindow *ok = dialog->FindWindow(wxID_OK);
        const SavePresetDialog::PhPrinterPartForTest part = save->ph_printer_part_for_test();
        std::string labels;
        for (const std::string &label : part.labels)
            labels += std::string(labels.empty() ? "" : ", ") + json_string(label);
        line.own += json_raw("items", "[" + items + "]") +
                    json_text("ok_enabled", ok != nullptr ? yes_no(ok->IsEnabled()) : std::string()) +
                    json_raw("ph_printer", "{\"shown\": " + json_string(yes_no(part.shown)) + ", \"labels\": [" +
                                               labels + "], \"chosen\": " + json_string(part.chosen) + "}");
    }
    else if (dynamic_cast<UnsavedChangesDialog *>(dialog) != nullptr)
    {
        std::string remember = "{}";
        for (wxWindow *window : descendants(dialog))
            if (auto *box = dynamic_cast<wxCheckBox *>(window))
            {
                remember = "{\"label\": " + json_string(to_utf8(box->GetLabel())) +
                           ", \"shown\": " + json_string(yes_no(box->IsShownOnScreen())) +
                           ", \"value\": " + json_string(box->GetValue() ? "1" : "0") + "}";
                break;
            }
        line.own += json_raw("remember", remember);
        if (auto *tree = dynamic_cast<DiffViewCtrl *>(find_named(dialog, "door.dlg.unsaved.tree")))
            line.own += tree_fields(*tree);
    }
}

// read:<name>: one control, nothing sent; a control not shown or disabled is read as it is
void ui_read_control(wxWindow *target, UiLine &line)
{
    line.describe(target);
    line.own = json_text("text", control_text(target));
    if (auto *combo = dynamic_cast<::ComboBox *>(target))
        line.own += json_text("painted", to_utf8(combo->GetLabel())) + json_int("selection", combo->GetSelection()) +
                    json_raw("items", combo_items(combo));
}

// shown: the text every named dropdown and selector paints, not the model's selection
void ui_shown(const UiScope &scope, UiLine &line)
{
    line.found = true;
    std::string combos;
    for (wxWindow *root : scope.roots)
        for (wxWindow *window : descendants(root))
            if (auto *combo = dynamic_cast<::ComboBox *>(window);
                combo != nullptr && to_utf8(combo->GetName()).compare(0, 5, "door.") == 0)
                combos += std::string(combos.empty() ? "" : ", ") + json_string(to_utf8(combo->GetName())) +
                          ": {\"text\": " + json_string(to_utf8(combo->GetLabel())) +
                          ", \"shown\": " + json_string(yes_no(combo->IsShownOnScreen())) + "}";
    line.own = json_raw("combos", "{" + combos + "}");
}

// page: a Settings page shown as the top bar shows it, then the titled page brought up as the settings search brings
// it up; plater goes back to Prepare. Navigation, not a door: it is run directly
void ui_page(const UiStep &step, UiLine &line)
{
    MainFrame *frame = wxGetApp().mainframe;
    const std::string &where = step.args.front();
    wxWindow *page = nullptr;
    if (where == "plater")
    {
        if (frame->m_modern_tabbar != nullptr)
            frame->m_modern_tabbar->SelectTab(ModernTabBar::TAB_PREPARE);
        else
            frame->select_tab(size_t(0));
        page = wxGetApp().plater();
    }
    else
    {
        Preset::Type type = Preset::TYPE_INVALID;
        Tab *tab = preset_type_of(where, type) ? wxGetApp().get_tab(type) : nullptr;
        if (tab == nullptr)
        {
            line.refused = "not_found";
            line.error = "unknown page " + where;
            return;
        }
        frame->select_tab(tab);
        if (step.args.size() > 1)
            tab->activate_option(std::string(), from_u8(step.args[1]), {});
        page = tab;
    }
    if (page != nullptr)
        line.describe(page);
    line.own = json_text("page", step.args.size() > 1 ? step.args[1] : where) + json_text("delivery", "direct");
}

// One ui step: the scope from @<dialog>, the target found and gated, the verb run, one line traced
void run_ui_step(const std::string &action, const std::string &rest)
{
    const UiStep step = parse_ui_step(rest);
    UiLine line;
    UiScope scope;
    const auto finish = [&action, &line]()
    {
        trace_script(action, line.fields());
    };
    const size_t args = step.args.size();
    const bool dialog_read = step.verb == "read" && args == 0;
    if (step.verb == "tick" && step.kind != "unsaved")
    {
        if (wxDialog *top = top_modal_dialog())
        {
            line.top = dialog_kind(top);
            line.top_title = to_utf8(top->GetTitle());
        }
        line.refused = "wrong_dialog";
        line.error = "tick needs @unsaved";
        finish();
        return;
    }
    if (dialog_read && !step.has_dialog)
    {
        // A read of the top dialog without @ reads whatever is shown, no dialog included
        scope.top = top_modal_dialog();
        if (scope.top != nullptr)
        {
            line.top = dialog_kind(scope.top);
            line.top_title = to_utf8(scope.top->GetTitle());
        }
    }
    else if (!resolve_scope(step, scope, line))
    {
        finish();
        return;
    }
    if (wxGetApp().mainframe == nullptr)
        line.error = "no main frame";
    else if (step.verb == "page" && (args == 1 || args == 2))
        ui_page(step, line);
    else if (step.verb == "press" && args == 1)
    {
        if (wxWindow *target = find_target(scope, step.args[0], line); gate_target(target, line))
            ui_press(target, line);
    }
    else if (step.verb == "pick" && args == 2)
    {
        if (wxWindow *target = find_target(scope, step.args[0], line); gate_target(target, line))
            ui_pick(target, step.args[1], line);
    }
    else if (step.verb == "set" && args == 2)
    {
        if (wxWindow *target = find_target(scope, step.args[0], line); gate_target(target, line))
            ui_set(target, step.args[1], line);
    }
    else if (step.verb == "tick" && args == 2 && (step.args[1] == "0" || step.args[1] == "1"))
        ui_tick(scope, step.args[0], step.args[1] == "1", line);
    else if (dialog_read)
        ui_read_dialog(scope, line);
    else if (step.verb == "read" && args == 1)
    {
        if (wxWindow *target = find_target(scope, step.args[0], line))
            ui_read_control(target, line);
        else
            line.refused = "not_found";
    }
    else if (step.verb == "shown" && args == 0)
        ui_shown(scope, line);
    else
        line.error = "unknown verb or arguments";
    finish();
}

// Runs one step of the script; false when it closed the frame, which ends the script
bool run_script_action(const ScriptStep &step)
{
    const std::string &action = step.action;
    if (!step.error.empty())
    {
        trace_script(action, json_text("error", step.error));
        return true;
    }
    if (action == "close")
    {
        trace_script(action, "");
        close_frame();
        return false;
    }
    if (action == "close:ask")
    {
        trace_script(action, "");
        // From the event loop, so the close's questions never run their modal loops inside this step's timer
        wxGetApp().CallAfter(
            []()
            {
                if (wxGetApp().mainframe != nullptr)
                    wxGetApp().mainframe->Close(false);
            });
        return true;
    }
    if (action == "close:twice")
    {
        trace_script(action, "");
        // Both queued now: the event loop runs every queued call before it idles, so the second close reaches the
        // frame before the idle that deletes it
        for (int i = 0; i < 2; ++i)
            wxGetApp().CallAfter(
                []()
                {
                    if (wxGetApp().mainframe != nullptr)
                        wxGetApp().mainframe->Close(false);
                });
        return false;
    }
    if (action == "end_session")
    {
        trace_script(action, "");
        end_session();
        return true;
    }
    Plater *plater = wxGetApp().plater();
    if (plater == nullptr)
    {
        trace_script(action, json_text("error", "no plater"));
        return true;
    }
    if (action == "select")
    {
        // As a click on the first object in the object list runs it (select_as_clicks' first step)
        ObjectList *list = wxGetApp().obj_list();
        if (list->GetModel()->IsEmpty())
        {
            trace_script(action, selection_fields(*plater) + json_text("error", "no object"));
            return true;
        }
        list->UnselectAll();
        list->Select(list->GetModel()->GetItemById(0));
        list->selection_changed();
        trace_script(action, selection_fields(*plater));
    }
    else if (action == "deselect")
    {
        plater->deselect_all();
        trace_script(action, selection_fields(*plater));
    }
    else if (action == "count")
        trace_script(action, selection_fields(*plater));
    else if (action == "add_shape")
    {
        wxGetApp().obj_list()->load_shape_object("Box");
        trace_script(action, selection_fields(*plater));
    }
    else if (action.compare(0, 13, "select:range:") == 0)
        script_select_range(*plater, action, action.substr(13));
    else if (action == "select:layers")
        script_select_layers(action);
    else if (action == "ranges")
        script_ranges(*plater, action);
    else if (action.compare(0, 13, "range_height:") == 0)
        script_range_height(*plater, action, action.substr(13));
    else if (action == "refresh")
        script_refresh(action);
    // Before the focus: branch, which answers any other target as unknown
    else if (action.compare(0, 14, "focus:setting:") == 0)
        script_focus_setting(*plater, action, action.substr(14));
    else if (action.compare(0, 11, "focus:page:") == 0)
        script_focus_page(*plater, action, action.substr(11));
    else if (action.compare(0, 6, "focus:") == 0)
        script_focus(*plater, action, action.substr(6));
    else if (action == "click_object")
        script_click_object(*plater, action);
    else if (action.compare(0, 12, "click_field:") == 0)
        script_click_field(*plater, action, action.substr(12), false);
    else if (action.compare(0, 13, "click_beside:") == 0)
        script_click_field(*plater, action, action.substr(13), true);
    else if (action == "pointer:off")
        script_pointer_off(*plater, action);
    else if (action.compare(0, 4, "key:") == 0)
        script_key(*plater, action, action.substr(4));
    else if (action == "gizmo:cut")
        script_open_cut(*plater, action);
    else if (action == "state")
        script_state(*plater, action);
    else if (action == "filaments")
        script_filaments(action);
    else if (action.compare(0, 8, "presets:") == 0)
        script_presets(action, action.substr(8));
    else if (action.compare(0, 13, "rename_check:") == 0)
        script_rename_check(action, action.substr(13));
    else if (action.compare(0, 7, "rename:") == 0)
        script_rename(action, action.substr(7));
    else if (action.compare(0, 7, "option:") == 0)
        script_option(action, action.substr(7));
    else if (action.compare(0, 5, "type:") == 0)
        script_type(*plater, action, action.substr(5));
    else if (action.compare(0, 8, "setting:") == 0)
        script_setting(action, action.substr(8));
    else if (action.compare(0, 13, "undo:setting:") == 0)
        script_undo_setting(action, action.substr(13));
    else if (action.compare(0, 13, "tick:setting:") == 0)
        script_tick_setting(action, action.substr(13));
    else if (action.compare(0, 5, "page:") == 0)
        script_page_field(action, action.substr(5));
    else if (action.compare(0, 9, "override:") == 0)
        script_override(*plater, action, action.substr(9));
    else if (action.compare(0, 12, "import_orca:") == 0)
        script_import_orca(action, action.substr(12));
    else if (action.compare(0, 3, "ui:") == 0)
        run_ui_step(action, action.substr(3));
    else
        trace_script(action, json_text("error", "unknown action"));
    return true;
}

// Set once a step closed the frame; a step armed before that runs nothing
bool s_script_ended = false;

// Each step schedules the next at its time after the start before it runs, so the steps run in order whatever each one
// takes, and a modal loop a step enters runs the later steps from inside it
void run_script_step(size_t index)
{
    if (index >= s_script.size() || s_script_ended)
        return;
    if (index + 1 < s_script.size())
        after_ms(int(std::max<long long>(0, s_script[index + 1].ms - script_ms())),
                 [index]() { run_script_step(index + 1); });
    if (!run_script_action(s_script[index]))
        s_script_ended = true;
}

// Read once and started once, whichever of the window and the load calls it first
void start_key_script()
{
    if (s_script_started || env("PREFLIGHT_KEY_SCRIPT").empty())
        return;
    s_script_started = true;
    s_script = parse_key_script(env("PREFLIGHT_KEY_SCRIPT"));
    wxGetApp().CallAfter(
        []()
        {
            s_script_start = std::chrono::steady_clock::now();
            if (!s_script.empty())
                after_ms(s_script.front().ms, []() { run_script_step(0); });
        });
}
#endif

} // namespace

void on_window_up(GUI_App &app)
{
    // Registered for the rest of the process and never deleted, since wx asserts on a filter destroyed while still
    // registered. Nothing is registered when the file cannot be opened.
    if (const std::string path = env("PREFLIGHT_COMMAND_TRACE"); !path.empty())
    {
        auto trace = std::make_unique<CommandTrace>(path);
        if (trace->is_open())
            wxEvtHandler::AddFilter(trace.release());
    }

    if (const std::string dir = env("PREFLIGHT_DUMP_SIDEBAR"); !dir.empty())
        app.CallAfter([&app, dir]() { dump_registry(app, dir); });

#if defined(PREFLIGHT_CRASH_REPORT) && defined(PREFLIGHT_TEST_HOOKS)
    // PREFLIGHT_CRASH_TEST=<kind>@ui: the fault fires on the UI thread from a one-shot timer, once the crash
    // recovery's timer has ticked and the start-up's deferred work has run
    if (const std::string spec = env("PREFLIGHT_CRASH_TEST");
        spec.size() > 3 && spec.compare(spec.size() - 3, 3, "@ui") == 0)
        after_ms(3000, []() { Luminary::crash::crash_test_point("ui"); });
#endif

    // The frame closes as after the registry dump
    if (const std::string path = env("PREFLIGHT_GUI_PROBE"); !path.empty())
        app.CallAfter(
            [&app, path]()
            {
                GuiBudget::run_probe(path, [&app](wxWindow *parent, const wxString &label)
                                     { return app.sidebar().create_probe_group_box(parent, label); });
                after_ms(2000, close_frame);
            });

    // With ",edit" in Edit Visibility mode, so a screenshot shows a settings panel without a click
    if (const std::string tab = env("PREFLIGHT_SIDEBAR_TAB"); !tab.empty())
    {
        const int index = std::atoi(tab.c_str());
        const bool edit = tab.find(",edit") != std::string::npos;
        app.CallAfter(
            [&app, index, edit]()
            {
                if (app.plater() == nullptr)
                    return;
                if (edit)
                    app.sidebar().SetEditVisibilityMode(true);
                app.sidebar().select_sidebar_tab(index);
            });
    }

    // An open delay of 0 opens once the command-line load has returned and the panel's rows are
    // built for the loaded printer (on_loaded), whatever that takes
    if (const std::string spec = env("PREFLIGHT_OPEN_OVERRIDES"); !spec.empty())
    {
        int open_ms = 0, close_ms = 0;
        std::sscanf(spec.c_str(), "%d,%d", &open_ms, &close_ms);
        if (open_ms == 0)
            s_open_after_load = true;
        else
            after_ms(open_ms, open_first_object_overrides);
        if (close_ms > 0)
            after_ms(close_ms, close_frame);
    }

    // A lowered count resets the assignments above it; the trace records extruders.assignments_reset
    // when one was. With ",snapshot" an undo snapshot is taken first, as an edit made before the count
    // change leaves one.
    if (const std::string spec = env("PREFLIGHT_SET_EXTRUDERS"); !spec.empty())
    {
        int count = 0, delay_ms = 0;
        std::sscanf(spec.c_str(), "%d,%d", &count, &delay_ms);
        const bool snapshot = spec.find(",snapshot") != std::string::npos;
        if (count > 0)
            after_ms(delay_ms,
                     [count, snapshot]()
                     {
                         if (wxGetApp().plater() == nullptr)
                             return;
                         if (snapshot)
                             wxGetApp().plater()->take_snapshot(std::string("Test hook: before the extruder count"));
                         wxGetApp().sidebar().set_printer_extruders_count(count);
                     });
    }

    // PREFLIGHT_SET_OPTION=<entry>[|<entry>...], entry <ms>:<target>:[<key>=<value>[;<key>=<value>...]], target print,
    // filament, filament@<n> (extruder n, from 1) or printer: at <ms>, for filament@<n> the Filament tab is put on
    // extruder n first; then each value is set in the tab's edited preset ("<name>#<i>" sets element i alone) and the
    // tab's fields and dirty state follow. Traced as action set_option (target; set: the assignments applied, joined
    // by ;; error: what was not applied and why)
    if (const std::string spec = env("PREFLIGHT_SET_OPTION"); !spec.empty())
        start_set_option(spec);

    // PREFLIGHT_UNSAVED_CHANGES=<ms>:<path>:<answer>[:<keys>], path switch:<type>:<preset name>, save or new_project,
    // answer save, transfer, discard or cancel, keys the rows to untick by their full keys, comma separated: at <ms>
    // the unsaved-changes dialog's answer is set, so the next dialog takes it without being shown, and the path is
    // entered: the preset selected in that type's tab, the Save that exporting a configuration bundle asks for, or the
    // Keep a new project asks for. Traced as action unsaved_changes (path; answer; taken; rows: every row of the dialog
    // as <type>/<full key>=<1 ticked, 0 unticked>, joined by |; result: what the path's function returned)
    if (const std::string spec = env("PREFLIGHT_UNSAVED_CHANGES"); !spec.empty())
    {
        UnsavedChangesStep step;
        std::string error;
        if (parse_unsaved_changes(spec, step, error))
            after_ms(step.ms, [step]() { run_unsaved_changes(step); });
        else
            trace_script("unsaved_changes", json_text("error", error));
    }

    // PREFLIGHT_OPEN_NOZZLES_AT_MS=<ms>[,<extruder>]: the nozzle editor opened on the Printer tab as that extruder's
    // gear opens it, so a capture of the dialog needs no click; it stays open (modal) until the process ends. The
    // extruder is zero-based, 0 when absent; a negative or non-numeric one opens nothing, and one past the printer's
    // count opens nothing either (the editor refuses it)
    if (const std::string spec = env("PREFLIGHT_OPEN_NOZZLES_AT_MS"); !spec.empty())
    {
        int extruder = 0;
        bool valid = true;
        if (const size_t comma = spec.find(','); comma != std::string::npos)
        {
            // The whole rest must be the number: "2x" and an empty rest are rejected
            char trailing = 0;
            valid = std::sscanf(spec.c_str() + comma + 1, "%d%c", &extruder, &trailing) == 1 && extruder >= 0;
        }
        if (valid)
            after_ms(std::atoi(spec.c_str()),
                     [extruder]()
                     {
                         if (auto *tab = dynamic_cast<TabPrinter *>(wxGetApp().get_tab(Preset::TYPE_PRINTER)))
                             tab->edit_nozzles(size_t(extruder));
                     });
    }

    // PREFLIGHT_OPEN_TUNED_NOZZLE_AT_MS=<ms>: the Tuned for nozzle dialog opened as the Tuned for nozzle gear opens
    // it, so a capture of the dialog needs no click; it stays open (modal) until the process ends
    if (const std::string spec = env("PREFLIGHT_OPEN_TUNED_NOZZLE_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()), []() { choose_tuned_nozzle(wxGetApp().mainframe); });

    // PREFLIGHT_TUNED_NOZZLE_ADD=<row>,<ms>: at <ms>, the open Tuned for nozzle dialog's row <row> (zero-based) runs
    // its Add to printer as a click on the button does, so a capture of the added row needs no click. The timer fires
    // inside the dialog's modal loop. A missing comma, a row that is not a non-negative integer, a row past the
    // dialog's rows or not greyed, a disabled button, or no open dialog does nothing
    if (const std::string spec = env("PREFLIGHT_TUNED_NOZZLE_ADD"); !spec.empty())
    {
        const size_t comma = spec.find(',');
        bool valid = comma != std::string::npos && comma > 0;
        size_t row = 0;
        for (size_t i = 0; valid && i < comma; ++i)
        {
            // Digits only, no sign and no space; a value past any dialog stops at twice kMaxNozzles (the printer's
            // list and the pin's records), past every row
            const char c = spec[i];
            if (c < '0' || c > '9')
            {
                valid = false;
                break;
            }
            row = std::min(row * 10 + size_t(c - '0'), 2 * Luminary::kMaxNozzles);
        }
        if (valid)
            after_ms(std::atoi(spec.c_str() + comma + 1),
                     [row]()
                     {
                         if (TunedNozzlesDialog *dlg = TunedNozzlesDialog::open_dialog())
                             dlg->click_add_to_printer(row);
                     });
    }

    // PREFLIGHT_NOZZLE_IDENTIFIER=<row>,<ms>,<text>: at <ms>, row <row> (zero-based) of the open nozzle editor takes
    // <text> as its identifier and the editor's OK runs as a click does, so the spelling rule and the written profile
    // can be captured without typing. <text> is everything after the second comma: it may be empty (the identifier
    // cleared) and may hold commas. The timer fires inside the editor's modal loop (PREFLIGHT_OPEN_NOZZLES_AT_MS opens
    // it). Fewer than two commas, a row that is not a non-negative integer, a row past the editor's rows, or no open
    // editor does nothing
    if (const std::string spec = env("PREFLIGHT_NOZZLE_IDENTIFIER"); !spec.empty())
    {
        size_t row = 0;
        int ms = 0;
        std::string text;
        if (parse_row_ms_text(spec, Luminary::kMaxNozzles, row, ms, text))
            after_ms(ms,
                     [row, text]()
                     {
                         if (NozzlesDialog *dlg = NozzlesDialog::open_dialog())
                             dlg->set_identifier_and_ok(row, from_u8(text));
                     });
    }

    // PREFLIGHT_SHOW_PRINTER_PAGE=<page title>,<ms> and PREFLIGHT_SHOW_PRINT_PAGE=<page title>,<ms>: the Printer
    // Settings or the Print Settings tab brought up on that page (an untranslated title, "Extruder 1", "Nozzle"),
    // as the settings search opens it, so a capture of the page needs no click
    for (const auto &[variable, type] : {std::pair{"PREFLIGHT_SHOW_PRINTER_PAGE", Preset::TYPE_PRINTER},
                                         std::pair{"PREFLIGHT_SHOW_PRINT_PAGE", Preset::TYPE_PRINT}})
        if (const std::string spec = env(variable); !spec.empty())
        {
            const size_t comma = spec.rfind(',');
            const std::string page = spec.substr(0, comma);
            const int delay_ms = comma == std::string::npos ? 0 : std::atoi(spec.c_str() + comma + 1);
            after_ms(delay_ms,
                     [page, type]()
                     {
                         if (Tab *tab = wxGetApp().get_tab(type))
                             tab->activate_option(std::string(), from_u8(page), {});
                     });
        }

    // PREFLIGHT_NOZZLE_ACTIONS=<ms>:<verb>[:<extruder>[:<row>]][;...]: at <ms>, one of
    //   install:<extruder>:<row>  the nozzle editor's OK with row <row> of the printer's list picked for the extruder
    //                             and the list unchanged
    //   undo                      the undo of the last OK or pick
    //   countundo                 the undo mark of the sidebar Printer panel's extruder count row
    //   pick:<extruder>:<row>     row <row> picked in the extruder's sidebar nozzle selector, its event sent through
    //                             the selector so its own handler installs it
    //   equalize                  extruder 1's nozzle installed on every extruder, as the single-extruder
    //                             multi-material question's Yes does
    //   semm:<0|1>                the sidebar Printer panel's "Single Extruder Multi Material" checkbox set and its
    //                             handler run, the question included
    // as the dialog, the selectors and the rows' arrows do them, so the marks they leave can be captured without a
    // click. Each verb is matched exactly; an unknown verb or a missing argument does nothing
    if (const std::string spec = env("PREFLIGHT_NOZZLE_ACTIONS"); !spec.empty())
    {
        enum class NozzleAction
        {
            Install,
            Undo,
            CountUndo,
            Pick,
            Equalize,
            Semm
        };
        std::istringstream actions(spec);
        std::string action;
        while (std::getline(actions, action, ';'))
        {
            int ms = 0, extruder = 0, row = 0;
            char verb[16] = {0};
            const int fields = std::sscanf(action.c_str(), "%d:%15[a-z]:%d:%d", &ms, verb, &extruder, &row);
            if (fields < 2)
                continue;
            const std::string name(verb);
            // The verb runs to the next colon or the end, so "undo2" is no "undo"
            const size_t verb_end = action.find(':') + 1 + name.size();
            if (verb_end < action.size() && action[verb_end] != ':')
                continue;
            std::optional<NozzleAction> matched;
            if (name == "install" && fields == 4)
                matched = NozzleAction::Install;
            else if (name == "undo")
                matched = NozzleAction::Undo;
            else if (name == "countundo")
                matched = NozzleAction::CountUndo;
            else if (name == "pick" && fields == 4)
                matched = NozzleAction::Pick;
            else if (name == "equalize")
                matched = NozzleAction::Equalize;
            // The third number is the checkbox's state
            else if (name == "semm" && fields >= 3)
                matched = NozzleAction::Semm;
            if (!matched)
                continue;
            after_ms(ms,
                     [kind = *matched, extruder, row]()
                     {
                         if (wxGetApp().preset_bundle == nullptr)
                             return;
                         if (kind == NozzleAction::CountUndo)
                         {
                             wxGetApp().sidebar().undo_printer_extruders_count();
                             return;
                         }
                         if (kind == NozzleAction::Undo)
                         {
                             wxGetApp().undo_nozzles();
                             return;
                         }
                         if (kind == NozzleAction::Pick)
                         {
                             if (extruder >= 0)
                                 wxGetApp().sidebar().pick_nozzle(size_t(extruder), row);
                             return;
                         }
                         if (kind == NozzleAction::Equalize)
                         {
                             wxGetApp().equalize_nozzles_to_first();
                             return;
                         }
                         if (kind == NozzleAction::Semm)
                         {
                             wxGetApp().sidebar().set_printer_semm(extruder != 0);
                             return;
                         }
                         const DynamicPrintConfig &config =
                             wxGetApp().preset_bundle->printers.get_edited_preset().config;
                         const PrinterNozzles nozzles = printer_nozzles(config);
                         std::vector<int> installed = nozzles.installed;
                         if (extruder < 0 || size_t(extruder) >= installed.size() || row < 0 ||
                             size_t(row) >= nozzles.list.size())
                             return;
                         installed[size_t(extruder)] = row;
                         wxGetApp().commit_nozzles(nozzles.list, installed);
                     });
        }
    }

    // PREFLIGHT_OPEN_BED_TYPES_AT_MS=<ms>: the build plates editor opened on the Printer tab as the build plate
    // selectors' gear opens it, so a capture of the dialog needs no click; it stays open (modal) until the process ends
    if (const std::string spec = env("PREFLIGHT_OPEN_BED_TYPES_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()),
                 []()
                 {
                     if (auto *tab = dynamic_cast<TabPrinter *>(wxGetApp().get_tab(Preset::TYPE_PRINTER)))
                         tab->edit_bed_types();
                 });

    // PREFLIGHT_BED_TYPE_NAME=<row>,<ms>,<text>: at <ms>, row <row> (zero-based) of the open build plates editor takes
    // <text> as its name and the editor's OK runs as a click does, so the spelling rule and the written profile can be
    // captured without typing. <text> is everything after the second comma: it may be empty (which OK refuses) and may
    // hold commas. The timer fires inside the editor's modal loop (PREFLIGHT_OPEN_BED_TYPES_AT_MS opens it). Fewer than
    // two commas, a row that is not a non-negative integer, a row past the editor's rows, or no open editor does
    // nothing
    if (const std::string spec = env("PREFLIGHT_BED_TYPE_NAME"); !spec.empty())
    {
        size_t row = 0;
        int ms = 0;
        std::string text;
        if (parse_row_ms_text(spec, Luminary::kMaxBedTypes, row, ms, text))
            after_ms(ms,
                     [row, text]()
                     {
                         if (BedTypesDialog *dlg = BedTypesDialog::open_dialog())
                             dlg->set_name_and_ok(row, from_u8(text));
                     });
    }

    // PREFLIGHT_BED_TYPE_ACTIONS=<ms>:<verb>[:<row>][;...]: at <ms>, one of
    //   install:<row>  the build plates editor's OK with row <row> of the printer's list picked and the list unchanged
    //   undo           the undo of the last OK or pick
    //   pick:<row>     row <row> picked in the sidebar's build plate selector, its event sent through the selector so
    //                  its own handler installs it
    // as the dialog, the selector and the row's arrow do them, so the marks they leave can be captured without a click.
    // Each verb is matched exactly; an unknown verb or a missing argument does nothing
    if (const std::string spec = env("PREFLIGHT_BED_TYPE_ACTIONS"); !spec.empty())
    {
        enum class BedTypeAction
        {
            Install,
            Undo,
            Pick
        };
        std::istringstream actions(spec);
        std::string action;
        while (std::getline(actions, action, ';'))
        {
            int ms = 0, row = 0;
            char verb[16] = {0};
            const int fields = std::sscanf(action.c_str(), "%d:%15[a-z]:%d", &ms, verb, &row);
            if (fields < 2)
                continue;
            const std::string name(verb);
            // The verb runs to the next colon or the end, so "undo2" is no "undo"
            const size_t verb_end = action.find(':') + 1 + name.size();
            if (verb_end < action.size() && action[verb_end] != ':')
                continue;
            std::optional<BedTypeAction> matched;
            if (name == "install" && fields == 3)
                matched = BedTypeAction::Install;
            else if (name == "undo")
                matched = BedTypeAction::Undo;
            else if (name == "pick" && fields == 3)
                matched = BedTypeAction::Pick;
            if (!matched)
                continue;
            after_ms(ms,
                     [kind = *matched, row]()
                     {
                         if (wxGetApp().preset_bundle == nullptr)
                             return;
                         if (kind == BedTypeAction::Undo)
                         {
                             wxGetApp().undo_bed_types();
                             return;
                         }
                         if (kind == BedTypeAction::Pick)
                         {
                             wxGetApp().sidebar().pick_bed_type(row);
                             return;
                         }
                         const std::vector<Luminary::BedType> types = printer_bed_types(
                             wxGetApp().preset_bundle->printers.get_edited_preset().config);
                         if (row < 0 || size_t(row) >= types.size())
                             return;
                         wxGetApp().commit_bed_types(types, types[size_t(row)].name);
                     });
        }
    }

    // PREFLIGHT_TUNED_NOZZLE=<rows>,<ms>: at <ms>, the print profile's tuned nozzles set to the identities of rows
    // <rows> of the selected printer's edited nozzle list, a ';'-separated list of zero-based indices that may be
    // empty ("0;2,15000", ",15000"), through the write path the Tuned for nozzle dialog's OK uses, so the line's text
    // and marks can be captured without a click. No comma, an entry that is not a non-negative integer, or an index
    // past the list does nothing
    if (const std::string spec = env("PREFLIGHT_TUNED_NOZZLE"); !spec.empty())
    {
        const size_t comma = spec.rfind(',');
        bool valid = comma != std::string::npos;
        std::vector<size_t> rows;
        if (valid)
        {
            std::istringstream list(spec.substr(0, comma));
            std::string item;
            while (valid && std::getline(list, item, ';'))
            {
                // Digits only, no sign and no space; a value past any list stops at kMaxNozzles, past every index
                valid = !item.empty();
                size_t row = 0;
                for (const char c : item)
                {
                    if (c < '0' || c > '9')
                    {
                        valid = false;
                        break;
                    }
                    row = std::min(row * 10 + size_t(c - '0'), Luminary::kMaxNozzles);
                }
                rows.push_back(row);
            }
        }
        if (valid)
            after_ms(std::atoi(spec.c_str() + comma + 1),
                     [rows]()
                     {
                         if (wxGetApp().preset_bundle == nullptr)
                             return;
                         auto *tab = dynamic_cast<TabPrint *>(wxGetApp().get_tab(Preset::TYPE_PRINT));
                         if (tab == nullptr)
                             return;
                         const std::vector<Luminary::Nozzle> list =
                             printer_nozzles(wxGetApp().preset_bundle->printers.get_edited_preset().config).list;
                         std::vector<Luminary::Nozzle> pin;
                         for (const size_t row : rows)
                         {
                             if (row >= list.size())
                                 return;
                             pin.push_back(list[row]);
                         }
                         tab->set_tuned_nozzle(pin);
                     });
    }

    // One undo, as Ctrl+Z does; the trace then records whether the model still assigns an extruder
    // above the printer's count (model.extruders_above, 1 or 0)
    if (const std::string spec = env("PREFLIGHT_UNDO_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()),
                 []()
                 {
                     if (wxGetApp().plater() == nullptr)
                         return;
                     wxGetApp().plater()->undo();
                     const size_t count = size_t(std::max(1, wxGetApp().extruders_edited_cnt()));
                     GuiBudget::measure("model.extruders_above",
                                        wxGetApp().plater()->model().has_extruders_above(count) ? 1 : 0);
                     trace_first_object_x("model.first_object_x.after_undo");
                 });

    // A drag's move of the first object, 20 mm along X (model.first_object_x.* before and after)
    if (const std::string spec = env("PREFLIGHT_MOVE_OBJECT_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()), move_first_object);

    // <start ms>[,<rounds>[,<wait ms>[,<in preview>[,<undo>]]]]: rounds of copy, paste, mirror along X and slice
    // (paste_mirror.round)
    if (const std::string spec = env("PREFLIGHT_PASTE_MIRROR_AT_MS"); !spec.empty())
    {
        int start_ms = 0, rounds = 20, wait_ms = 8000, in_preview = 0, with_undo = 0;
        std::sscanf(spec.c_str(), "%d,%d,%d,%d,%d", &start_ms, &rounds, &wait_ms, &in_preview, &with_undo);
        after_ms(start_ms, [rounds, wait_ms, in_preview, with_undo]()
                 { paste_mirror_round(0, rounds, wait_ms, in_preview != 0, with_undo != 0); });
    }

    // A shape added as the bed's context menu adds it (Add Shape > Box by default), which selects it
    if (const std::string spec = env("PREFLIGHT_ADD_SHAPE_AT_MS"); !spec.empty())
    {
        const size_t comma = spec.find(',');
        const std::string shape = comma == std::string::npos ? std::string("Box") : spec.substr(comma + 1);
        after_ms(std::atoi(spec.c_str()),
                 [shape]()
                 {
                     if (wxGetApp().plater() != nullptr)
                         wxGetApp().obj_list()->load_shape_object(shape);
                 });
    }

    // The first object's X in the trace at that time (model.first_object_x.probe), and how many volumes
    // the 3D view's picking would miss: no raycaster, or one whose transform is not the volume's
    // (picking.volumes, picking.volumes_stale)
    if (const std::string spec = env("PREFLIGHT_PROBE_OBJECT_X_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()),
                 []()
                 {
                     if (wxGetApp().plater() == nullptr)
                         return;
                     trace_first_object_x("model.first_object_x.probe");
                     GLCanvas3D *canvas = wxGetApp().plater()->canvas3D();
                     const GLVolumeCollection &volumes = canvas->get_volumes();
                     std::vector<bool> covered(volumes.volumes.size(), false);
                     long long stale = 0;
                     if (auto *casters = canvas->get_raycasters_for_picking(SceneRaycaster::EType::Volume))
                         for (const auto &caster : *casters)
                         {
                             const int id = SceneRaycaster::decode_id(SceneRaycaster::EType::Volume, caster->get_id());
                             if (id < 0 || id >= int(volumes.volumes.size()))
                                 continue;
                             covered[id] = true;
                             if (!caster->get_transform().isApprox(volumes.volumes[id]->world_matrix()))
                                 ++stale;
                         }
                     const long long missing = std::count(covered.begin(), covered.end(), false);
                     GuiBudget::measure("picking.volumes", static_cast<long long>(volumes.volumes.size()));
                     GuiBudget::measure("picking.volumes_stale", stale);
                     GuiBudget::measure("picking.volumes_missing", missing);
                 });

    // Selection changes the way the user makes them, one step apart: a click on the first object in
    // the object list, Select All in the list, then in the 3D view the selection cleared and the
    // first object added
    if (const std::string spec = env("PREFLIGHT_SELECT_OBJECTS_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()), []() { select_as_clicks(0); });

    // As Help > About opens it (its HTML panel re-measures itself from a size event inside the
    // scrolled panel's update)
    if (const std::string spec = env("PREFLIGHT_OPEN_ABOUT_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()), []() { about(); });

    // The crash gate closes a GUI it cannot reach through a window system by creating <folder>/close-<pid>
    if (const std::string folder = env("PREFLIGHT_CLOSE_WHEN"); !folder.empty())
        start_close_when(folder);

    // PREFLIGHT_RESTART_AT_MS=<ms>: the restart a language or theme change in Preferences makes (a new process image
    // on Linux and macOS, the GUI recreated in place on Windows). The variable is removed first, so a restarted image,
    // which inherits the environment, does not restart again.
    if (const std::string spec = env("PREFLIGHT_RESTART_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()),
                 []()
                 {
                     wxUnsetEnv("PREFLIGHT_RESTART_AT_MS");
                     if (wxGetApp().mainframe != nullptr)
                         wxGetApp().recreate_GUI(_L("Restart application") + dots);
                 });

#ifdef _WIN32
    if (const std::string spec = env("PREFLIGHT_END_SESSION_AT_MS"); !spec.empty())
        after_ms(std::atoi(spec.c_str()), end_session);

    // Without a project on the command line the key script starts with the window; with one, on_loaded starts it
    if (app.init_params == nullptr || app.init_params->input_files.empty())
        start_key_script();
#endif

    // That long after the start-up prebuild begins, the panel rebuilds as a DPI change makes it, so
    // the rebuild lands inside the chunked build (traced as overrides.build.restarted)
    if (const std::string spec = env("PREFLIGHT_REBUILD_OVERRIDES_AT_MS"); !spec.empty() && app.plater() != nullptr)
    {
        const int delay_ms = std::atoi(spec.c_str());
        app.obj_settings()->set_on_prebuild_begin(
            [delay_ms]()
            {
                after_ms(delay_ms,
                         []()
                         {
                             if (wxGetApp().plater() != nullptr)
                                 wxGetApp().obj_settings()->msw_rescale();
                         });
            });
    }
}

void on_loaded(GUI_App &app)
{
    // After the load's own deferred work and the start-up prebuild, so the captured frames are settled
    if (!env("PREFLIGHT_RENDER_STEPS").empty())
        app.CallAfter([]() { when_prebuilt([]() { after_ms(1500, start_render_steps); }); });

#ifdef _WIN32
    start_key_script();
#endif

    const std::string printer = env("PREFLIGHT_SELECT_PRINTER");
    if (!s_open_after_load && printer.empty())
        return;
    // After the load's own deferred work, once the start-up prebuild is done
    app.CallAfter([printer]() { when_prebuilt([printer]() { switch_printer_then_open(printer); }); });
}

} // namespace GuiTestHooks
} // namespace DSKY
