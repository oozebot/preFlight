///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Oleksandra Iushchenko @YuSanka, Enrico Turri @enricoturri1966, Lukáš Matěna @lukasmatena, Lukáš Hejl @hejllukas, Tomáš Mészáros @tamasmeszaros, Vojtěch Bubník @bubnikv, Pavel Mikuš @Godrak, David Kocík @kocikdav, Filip Sykala @Jony01, Vojtěch Král @vojtechkral
///|/ Copyright (c) 2021 Mathias Rasmussen
///|/ Copyright (c) 2020 rongith
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "luminary/core/Prelude.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/model/schema/emboss/TextConfiguration.hpp"
#include "luminary/model/build_volume/BuildVolume.hpp" // IWYU pragma: keep
#include "luminary/model/edit/ModelProcessing.hpp"
#include "luminary/format/reader/FileReader.hpp"
// The crash report's breadcrumbs for the edits made from the object list
#include "luminary/platform/crash/CrashReport.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
// Which objects belong to the open calibration test
#include "luminary/calibration/Calibration.hpp"
#include "GUI_ObjectList.hpp"
#include "GUI_Factories.hpp"
#include "GUI_ObjectManipulation.hpp"
#include "GUI_ObjectLayers.hpp"
#include "GUI_ObjectSettings.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "BitmapComboBox.hpp"
#include "GalleryDialog.hpp"
#include "MainFrame.hpp"
#include "DSKY/Utils/UndoRedo.hpp"
#include "Gizmos/GLGizmoCut.hpp"
#include "Gizmos/GLGizmoScale.hpp"

#include "luminary/model/beds/MultipleBeds.hpp"

#include "OptionsGroup.hpp"
#ifdef __APPLE__
#include "DSKY/Utils/MacDarkMode.hpp"
#endif
#include "Tab.hpp"
#include "Widgets/RedrawLock.hpp"
#include "wxExtensions.hpp"
#include "luminary/model/scene/Model.hpp"
#include "GLCanvas3D.hpp"
#include "Selection.hpp"
#include "format.hpp"
#include "NotificationManager.hpp"
#include "MsgDialog.hpp"

#include <boost/algorithm/string.hpp>
#include <wx/progdlg.h>
#include <wx/listbook.h>
#include <wx/numformatter.h>
#ifdef __WXOSX__
#include "ObjectListMac.hpp"
#endif
#include <wx/bookctrl.h> // IWYU pragma: keep

#include "DSKY/Utils/FixModelByWin10.hpp"

#ifdef __WXMSW__
#include "wx/uiaction.h"
#endif /* __WXMSW__ */

#ifdef _WIN32
#include <windows.h>
#include <commctrl.h> // SetWindowSubclass for the themed object-list border
#include "Widgets/UIColors.hpp"
#endif

#ifdef __WXGTK__
#include <gtk/gtk.h>
#endif

namespace DSKY
{
using namespace Luminary;

wxDEFINE_EVENT(EVT_OBJ_LIST_OBJECT_SELECT, SimpleEvent);

static PrinterTechnology printer_technology()
{
    return wxGetApp().preset_bundle->printers.get_selected_preset().printer_technology();
}

static const Selection &scene_selection()
{
    return wxGetApp().plater()->canvas3D()->get_selection();
}

// Config from current edited printer preset
static DynamicPrintConfig &printer_config()
{
    return wxGetApp().preset_bundle->printers.get_edited_preset().config;
}

static int extruders_count()
{
    return wxGetApp().extruders_edited_cnt();
}

static void take_snapshot(const wxString &snapshot_name)
{
    Plater *plater = wxGetApp().plater();
    if (plater)
        plater->take_snapshot(snapshot_name);
}

// Notes an extruder change in the crash report's user actions as an edit of the extruder setting at the scope of the
// item's overrides, by its place among the print configuration's definitions, and takes the snapshot without noting
// it again as an other edit. A setting with no definition is noted as a plain other edit and counted.
static void take_extruder_snapshot(const wxString &snapshot_name, const wxDataViewItem &item)
{
    OverrideScope scope = OverrideScope::Object;
    ObjectSettings::scope_of(item, scope);
    const crash::SettingScope where = scope == OverrideScope::Part         ? crash::SettingScope::Part
                                      : scope == OverrideScope::Modifier   ? crash::SettingScope::Modifier
                                      : scope == OverrideScope::LayerRange ? crash::SettingScope::LayerRange
                                                                           : crash::SettingScope::Object;
    const int64_t payload = crash::setting_edit_payload(print_config_def.options, "extruder", where, 1);
    if (payload == 0)
        DBG_COUNT_LOAD("CRASH_SETTING_EDIT_UNNAMED");
    crash::note_action(crash::Action::EditOther, payload);
    Plater::CrashActionNote crash_note(crash::Action::EditOther, false);
    take_snapshot(snapshot_name);
}

// True for an object of the calibration test that is open
static bool is_calibration_object(const ModelObject *object)
{
    const CalibrationPtr &calibration = wxGetApp().model().calibration();
    return calibration && object != nullptr && calibration->owns(object->id());
}

#ifdef _WIN32
// Recolor the native wxBORDER_SIMPLE frame with the themed section_border (matching the group frames /
// settings tree) instead of the native DarkMode_Explorer gray. The generic wxDataViewCtrl keeps its own
// MSWWindowProc private, so the border paint is hooked via a Win32 subclass on the control's HWND.
static LRESULT CALLBACK ObjectListBorderSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam, UINT_PTR id,
                                                     DWORD_PTR)
{
    if (msg == WM_NCDESTROY)
        ::RemoveWindowSubclass(hwnd, &ObjectListBorderSubclassProc, id);

    LRESULT res = ::DefSubclassProc(hwnd, msg, wParam, lParam);

    if (msg == WM_NCPAINT)
    {
        const wxColour c = UIColors::SectionBorder();
        if (c.IsOk())
        {
            if (HDC hdc = ::GetWindowDC(hwnd))
            {
                RECT wr;
                ::GetWindowRect(hwnd, &wr);
                RECT edge = {0, 0, wr.right - wr.left, wr.bottom - wr.top};
                HBRUSH brush = ::CreateSolidBrush(RGB(c.Red(), c.Green(), c.Blue()));
                ::FrameRect(hdc, &edge, brush);
                ::DeleteObject(brush);
                ::ReleaseDC(hwnd, hdc);
            }
        }
    }
    return res;
}
#endif

ObjectList::ObjectList(wxWindow *parent)
    : wxDataViewCtrl(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize,
#ifdef _WIN32
                     wxBORDER_SIMPLE |
#endif
                         wxDV_MULTIPLE)
{
    wxGetApp().UpdateDVCDarkUI(this, true);

#ifdef _WIN32
    // Themed border overlay (see ObjectListBorderSubclassProc).
    ::SetWindowSubclass((HWND) GetHWND(), &ObjectListBorderSubclassProc, 1, 0);
#endif

    // create control
    create_objects_ctrl();

    // describe control behavior
    Bind(wxEVT_DATAVIEW_SELECTION_CHANGED,
         [this](wxDataViewEvent &event)
         {

    // detect the current mouse position here, to pass it to list_manipulation() method
    // if we detect it later, the user may have moved the mouse pointer while calculations are performed, and this would mess-up the HitTest() call performed into list_manipulation()
    // Fix for context menu issue
#ifndef __WXOSX__
             const wxPoint mouse_pos = this->get_mouse_position_in_control();
#endif

#ifndef __APPLE__
             // On Windows and Linux:
             // It's not invoked KillFocus event for "temporary" panels (like "Manipulation panel", "Settings", "Layer ranges"),
             // if we change selection in object list.
             // Fix for object list issue
             // But, if we call SetFocus() for ObjectList it will cause an invoking of a KillFocus event for "temporary" panels
             this->SetFocus();
#else
        // To avoid selection update from SetSelection() and UnselectAll() under osx
        if (m_prevent_list_events)
            return;
#endif // __APPLE__

        /* For multiple selection with pressed SHIFT, 
         * event.GetItem() returns value of a first item in selection list 
         * instead of real last clicked item.
         * So, let check last selected item in such strange way
         */
#ifdef __WXMSW__
             // Workaround for entering the column editing mode on Windows. Simulate keyboard enter when another column of the active line is selected.
             int new_selected_column = -1;
#endif //__WXMSW__
             if (wxGetKeyState(WXK_SHIFT))
             {
                 wxDataViewItemArray sels;
                 GetSelections(sels);
                 if (!sels.empty() && sels.front() == m_last_selected_item)
                     m_last_selected_item = sels.back();
                 else
                     m_last_selected_item = event.GetItem();
             }
             else
             {
                 wxDataViewItem new_selected_item = event.GetItem();
#ifdef __WXMSW__
                 // Workaround for entering the column editing mode on Windows. Simulate keyboard enter when another column of the active line is selected.
                 wxDataViewItem item;
                 wxDataViewColumn *col;
                 this->HitTest(this->get_mouse_position_in_control(), item, col);
                 new_selected_column = (col == nullptr) ? -1 : (int) col->GetModelColumn();
                 if (new_selected_item == m_last_selected_item && m_last_selected_column != -1 &&
                     m_last_selected_column != new_selected_column)
                 {
                     // Mouse clicked on another column of the active row. Simulate keyboard enter to enter the editing mode of the current column.
                     wxUIActionSimulator sim;
                     sim.Char(WXK_RETURN);
                 }
#endif //__WXMSW__
                 m_last_selected_item = new_selected_item;
             }
#ifdef __WXMSW__
             m_last_selected_column = new_selected_column;
#endif //__WXMSW__

             selection_changed();

#ifndef __WXOSX__
             list_manipulation(mouse_pos);
#endif //__WXOSX__
         });

#ifdef __WXOSX__
    // Key events are not correctly processed by the wxDataViewCtrl on OSX.
    // Our patched wxWidgets process the keyboard accelerators.
    // On the other hand, using accelerators will break in-place editing on Windows & Linux/GTK (there is no in-place editing working on OSX for wxDataViewCtrl for now).
    //    Bind(wxEVT_KEY_DOWN, &ObjectList::OnChar, this);
    {
        // Accelerators
        wxAcceleratorEntry entries[33];
        entries[0].Set(wxACCEL_CTRL, (int) 'C', wxID_COPY);
        entries[1].Set(wxACCEL_CTRL, (int) 'X', wxID_CUT);
        entries[2].Set(wxACCEL_CTRL, (int) 'V', wxID_PASTE);
        entries[3].Set(wxACCEL_CTRL, (int) 'A', wxID_SELECTALL);
        entries[4].Set(wxACCEL_CTRL, (int) 'Z', wxID_UNDO);
        entries[5].Set(wxACCEL_CTRL, (int) 'Y', wxID_REDO);
        entries[6].Set(wxACCEL_NORMAL, WXK_DELETE, wxID_DELETE);
        entries[7].Set(wxACCEL_NORMAL, WXK_BACK, wxID_DELETE);
        entries[8].Set(wxACCEL_NORMAL, int('+'), wxID_ADD);
        entries[9].Set(wxACCEL_NORMAL, WXK_NUMPAD_ADD, wxID_ADD);
        entries[10].Set(wxACCEL_NORMAL, int('-'), wxID_REMOVE);
        entries[11].Set(wxACCEL_NORMAL, WXK_NUMPAD_SUBTRACT, wxID_REMOVE);
        entries[12].Set(wxACCEL_NORMAL, int('p'), wxID_PRINT);

        int numbers_cnt = 1;
        for (auto char_number : {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9'})
        {
            entries[12 + numbers_cnt].Set(wxACCEL_NORMAL, int(char_number), wxID_LAST + numbers_cnt);
            entries[22 + numbers_cnt].Set(wxACCEL_NORMAL, WXK_NUMPAD0 + numbers_cnt - 1, wxID_LAST + numbers_cnt);
            numbers_cnt++;
        }
        wxAcceleratorTable accel(33, entries);
        SetAcceleratorTable(accel);

        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->copy(); }, wxID_COPY);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->paste(); }, wxID_PASTE);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->select_item_all_children(); }, wxID_SELECTALL);
        this->Bind(
            wxEVT_MENU,
            [this](wxCommandEvent &evt)
            {
                // The Del accelerator fires here when the object list has focus. Let an active
                // gizmo (e.g. Measure) consume Delete first so it is not deleting the object.
                if (!wxGetApp().plater()->canvas3D()->get_gizmos_manager().process_delete_key())
                    this->remove();
            },
            wxID_DELETE);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->undo(); }, wxID_UNDO);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->redo(); }, wxID_REDO);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->increase_instances(); }, wxID_ADD);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->decrease_instances(); }, wxID_REMOVE);
        this->Bind(wxEVT_MENU, [this](wxCommandEvent &evt) { this->toggle_printable_state(); }, wxID_PRINT);

        for (int i = 0; i < 10; i++)
            this->Bind(
                wxEVT_MENU,
                [this, i](wxCommandEvent &evt)
                {
                    if (extruders_count() > 1 && i <= extruders_count())
                        this->set_extruder_for_selected_items(i);
                },
                wxID_LAST + i + 1);
    }
#else //__WXOSX__
    Bind(wxEVT_CHAR, [this](wxKeyEvent &event) { key_event(event); }); // doesn't work on OSX
#endif

#ifdef __WXMSW__
    GetMainWindow()->Bind(wxEVT_MOTION,
                          [this](wxMouseEvent &event)
                          {
                              set_tooltip_for_item(this->get_mouse_position_in_control());
                              event.Skip();
                          });

    GetMainWindow()->Bind(wxEVT_LEFT_DOWN,
                          [this](wxMouseEvent &event)
                          {
                              m_mouse_left_down = true;
                              event.Skip();
                          });
    GetMainWindow()->Bind(wxEVT_LEFT_UP,
                          [this](wxMouseEvent &event)
                          {
                              m_mouse_left_down = false;
                              event.Skip();
                          });
#endif //__WXMSW__

#ifdef __WXOSX__
    mac_track_mouse_moves(this);
    m_tooltip_timer.SetOwner(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) { show_hover_tooltip(); }, m_tooltip_timer.GetId());
    GetMainWindow()->Bind(wxEVT_MOTION,
                          [this](wxMouseEvent &event)
                          {
                              event.Skip();
                              const wxPoint pt = this->get_mouse_position_in_control();
                              wxDataViewItem item;
                              wxDataViewColumn *col = nullptr;
                              HitTest(pt, item, col);
                              const int em = wxGetApp().em_unit();
                              const bool on_icon = col != nullptr && col->GetTitle() == _("Name") && pt.x >= 2 * em &&
                                                   pt.x <= 4 * em;
                              if (item == m_hover_item && col == m_hover_column && on_icon == m_hover_on_icon)
                                  return;
                              m_hover_item = item;
                              m_hover_column = col;
                              m_hover_on_icon = on_icon;
                              hide_hover_tooltip();
                              if (item.IsOk() && col != nullptr)
                                  m_tooltip_timer.StartOnce(500);
                          });
    GetMainWindow()->Bind(wxEVT_LEAVE_WINDOW,
                          [this](wxMouseEvent &event)
                          {
                              event.Skip();
                              m_hover_item = wxDataViewItem(nullptr);
                              m_hover_column = nullptr;
                              hide_hover_tooltip();
                          });
    auto dismiss_hover_tooltip = [this](wxMouseEvent &event)
    {
        event.Skip();
        hide_hover_tooltip();
    };
    GetMainWindow()->Bind(wxEVT_LEFT_DOWN, dismiss_hover_tooltip);
    GetMainWindow()->Bind(wxEVT_RIGHT_DOWN, dismiss_hover_tooltip);
    GetMainWindow()->Bind(wxEVT_MOUSEWHEEL, dismiss_hover_tooltip);
#endif

    // The override column: a left click that goes down and up on the same cell opens the panel
    // for that row, once the click's own selection change has been processed.
    GetMainWindow()->Bind(wxEVT_LEFT_DOWN,
                          [this](wxMouseEvent &event)
                          {
                              event.Skip();
                              wxDataViewItem item;
                              wxDataViewColumn *col = nullptr;
                              HitTest(this->get_mouse_position_in_control(), item, col);
                              m_override_press_item = (item.IsOk() && col != nullptr &&
                                                       col->GetModelColumn() == colEditing)
                                                          ? item
                                                          : wxDataViewItem(nullptr);
                          });
    GetMainWindow()->Bind(wxEVT_LEFT_UP,
                          [this](wxMouseEvent &event)
                          {
                              event.Skip();
                              const wxDataViewItem pressed = m_override_press_item;
                              m_override_press_item = wxDataViewItem(nullptr);
                              if (!pressed.IsOk())
                                  return;
                              wxDataViewItem item;
                              wxDataViewColumn *col = nullptr;
#ifdef __WXOSX__
                              // The native table keeps the real mouse-up; wx synthesizes this event from
                              // the press once the table has handled the click, so its position is the
                              // press position and always lands on the pressed cell. The live pointer only
                              // has to be on the same row, which still rejects a drag released elsewhere
                              // without dropping a trackpad click that drifted out of the icon column.
                              HitTest(event.GetPosition(), item, col);
                              wxDataViewItem live;
                              wxDataViewColumn *live_col = nullptr;
                              HitTest(this->get_mouse_position_in_control(), live, live_col);
                              const bool released_on_cell = live == pressed;
#else
                              HitTest(this->get_mouse_position_in_control(), item, col);
                              const bool released_on_cell = true;
#endif
                              if (released_on_cell && item == pressed && col != nullptr &&
                                  col->GetModelColumn() == colEditing)
                                  CallAfter([this, item]() { open_overrides(item); });
                          });
#ifdef __WXGTK__
    // The tree view's click gesture claims a left press, so wxEVT_LEFT_DOWN never reaches the
    // control. The tree view's own press signal runs before that gesture and before the row is
    // selected, so the override cell's press is recorded from there. Returning FALSE leaves
    // selection, drag and the context menu to GTK.
    g_signal_connect(GtkGetTreeView(), "button-press-event",
                     G_CALLBACK(+[](GtkWidget *widget, GdkEventButton *event, gpointer data) -> gboolean
                                {
                                    if (event->type != GDK_BUTTON_PRESS || event->button != 1 ||
                                        event->window != gtk_tree_view_get_bin_window(GTK_TREE_VIEW(widget)))
                                        return FALSE;
                                    ObjectList *list = static_cast<ObjectList *>(data);
                                    wxDataViewItem item;
                                    wxDataViewColumn *col = nullptr;
                                    list->HitTest(list->get_mouse_position_in_control(), item, col);
                                    list->m_override_press_item = (item.IsOk() && col != nullptr &&
                                                                   col->GetModelColumn() == colEditing)
                                                                      ? item
                                                                      : wxDataViewItem(nullptr);
                                    // A GTK tree view keeps its selection on a press below the last
                                    // row; the other platforms clear it, so the list does too. The
                                    // programmatic clear raises no selection event, so the
                                    // selection handling runs here.
                                    if (!item.IsOk() && list->GetSelectedItemsCount() > 0)
                                    {
                                        list->UnselectAll();
                                        list->selection_changed();
                                    }
                                    return FALSE;
                                }),
                     this);
    // The tooltip follows the pointer as on Windows. The tree view's own motion signal is used
    // for the same reason as its press signal above: the native tree view keeps the pointer
    // events to itself, so nothing reaches the control as a wx event.
    g_signal_connect(GtkGetTreeView(), "motion-notify-event",
                     G_CALLBACK(+[](GtkWidget *, GdkEventMotion *, gpointer data) -> gboolean
                                {
                                    ObjectList *list = static_cast<ObjectList *>(data);
                                    list->set_tooltip_for_item(list->get_mouse_position_in_control());
                                    return FALSE;
                                }),
                     this);
    g_signal_connect(GtkGetTreeView(), "leave-notify-event",
                     G_CALLBACK(+[](GtkWidget *, GdkEventCrossing *, gpointer data) -> gboolean
                                {
                                    ObjectList *list = static_cast<ObjectList *>(data);
                                    list->set_tooltip_for_item(wxPoint(-1, -1)); // no cell: clears it
                                    return FALSE;
                                }),
                     this);
#endif // __WXGTK__

    Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU, &ObjectList::OnContextMenu, this);

    Bind(wxEVT_DATAVIEW_ITEM_BEGIN_DRAG, &ObjectList::OnBeginDrag, this);
    Bind(wxEVT_DATAVIEW_ITEM_DROP_POSSIBLE, &ObjectList::OnDropPossible, this);
    Bind(wxEVT_DATAVIEW_ITEM_DROP, &ObjectList::OnDrop, this);

    Bind(wxEVT_DATAVIEW_ITEM_EDITING_STARTED, &ObjectList::OnEditingStarted, this);
    Bind(wxEVT_DATAVIEW_ITEM_EDITING_DONE, &ObjectList::OnEditingDone, this);

    Bind(wxEVT_DATAVIEW_ITEM_VALUE_CHANGED, &ObjectList::ItemValueChanged, this);

    Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED,
         [this](wxDataViewEvent &event)
         {
             wxDataViewItem item;
             wxDataViewColumn *col;
             this->HitTest(this->get_mouse_position_in_control(), item, col);

             // if there is text item to editing, than edit just a name without Text marker
             if (auto type = m_objects_model->GetItemType(item);
                 type & (itObject | itVolume) && col->GetModelColumn() == colName)
             {
                 if (ModelObject *obj = object(m_objects_model->GetObjectIdByItem(item)))
                 {
                     if (type == itObject && obj->is_text())
                         m_objects_model->SetName(from_u8(obj->name), item);
                     else if (type == itVolume && obj->volumes[m_objects_model->GetVolumeIdByItem(item)]->is_text())
                     {
                         // we cant rename text parts
                         event.StopPropagation();
                         return;
                     }
                 }
             }

             this->EditItem(item, col);
             event.StopPropagation();
         });

    Bind(wxCUSTOMEVT_LAST_VOLUME_IS_DELETED, [this](wxCommandEvent &e) { last_volume_is_deleted(e.GetInt()); });

    Bind(wxEVT_SIZE, (
                         [this](wxSizeEvent &e)
                         {
#ifdef __WXGTK__
                             // On GTK, the EnsureVisible call is postponed to Idle processing (see wxDataViewCtrl::m_ensureVisibleDefered).
                             // So the postponed EnsureVisible() call is planned for an item, which may not exist at the Idle processing time, if this wxEVT_SIZE
                             // event is succeeded by a delete of the currently active item. We are trying our luck by postponing the wxEVT_SIZE triggered EnsureVisible(),
                             // which seems to be working as of now.
                             this->CallAfter([this]() { ensure_current_item_visible(); });
#else
                             ensure_current_item_visible();
#endif
                             e.Skip();
                         }));
}

ObjectList::~ObjectList()
{
    if (m_objects_model)
        m_objects_model->DecRef();
}

void ObjectList::set_min_height()
{
    if (m_items_count == size_t(-1))
        m_items_count = 7;
    int list_min_height = lround(2.25 * (m_items_count + 1) *
                                 wxGetApp().em_unit()); // +1 is for height of control header
    this->SetMinSize(wxSize(1, list_min_height));
}

void ObjectList::update_min_height()
{
    wxDataViewItemArray all_items;
    m_objects_model->GetAllChildren(wxDataViewItem(nullptr), all_items);
    size_t items_cnt = all_items.Count();
    if (items_cnt < 7)
        items_cnt = 7;
    else if (items_cnt >= 15)
        items_cnt = 15;

    if (m_items_count == items_cnt)
        return;

    m_items_count = items_cnt;
    set_min_height();
}

void ObjectList::create_objects_ctrl()
{
    /* Temporary workaround for the correct behavior of the Scrolled sidebar panel:
     * 1. set a height of the list to some big value 
     * 2. change it to the normal(meaningful) min value after first whole Mainframe updating/layouting
     */
    SetMinSize(wxSize(-1, 300 * wxGetApp().em_unit()));

    m_sizer = new wxBoxSizer(wxVERTICAL);
    m_sizer->Add(this, 1, wxGROW);

    m_objects_model = new ObjectDataViewModel;
    AssociateModel(m_objects_model);
    m_objects_model->SetAssociatedControl(this);
#if wxUSE_DRAG_AND_DROP && wxUSE_UNICODE
    EnableDragSource(wxDF_UNICODETEXT);
    EnableDropTarget(wxDF_UNICODETEXT);
#endif // wxUSE_DRAG_AND_DROP && wxUSE_UNICODE

    const int em = wxGetApp().em_unit();

    // column ItemName(Icon+Text) of the view control:
    // And Icon can be consisting of several bitmaps
    BitmapTextRenderer *bmp_text_renderer = new BitmapTextRenderer();
    bmp_text_renderer->set_can_create_editor_ctrl_function(
        [this]() { return m_objects_model->GetItemType(GetSelection()) & (itVolume | itObject); });
    // Name column expands to fill available space
    AppendColumn(new wxDataViewColumn(_L("Name"), bmp_text_renderer, colName, 20 * em, wxALIGN_LEFT, 0));

    // column PrintableProperty (Icon) of the view control:
    AppendBitmapColumn(" ", colPrint, wxDATAVIEW_CELL_INERT, 3 * em, wxALIGN_CENTER_HORIZONTAL, 0);

    // column Extruder of the view control - wider to fit content
    BitmapChoiceRenderer *bmp_choice_renderer = new BitmapChoiceRenderer();
    bmp_choice_renderer->set_can_create_editor_ctrl_function(
        [this]() { return m_objects_model->GetItemType(GetSelection()) & (itVolume | itLayer | itObject); });
    bmp_choice_renderer->set_default_extruder_idx([this]()
                                                  { return m_objects_model->GetDefaultExtruderIdx(GetSelection()); });
    AppendColumn(
        new wxDataViewColumn(_L("Extruder"), bmp_choice_renderer, colExtruder, 11 * em, wxALIGN_CENTER_HORIZONTAL, 0));

    // The override column: the icon that opens the panel, with the item's override count beside
    // it while it differs from the project
    AppendColumn(new wxDataViewColumn(_L("Overrides"), new BitmapTextRenderer(false, wxDATAVIEW_CELL_INERT), colEditing,
                                      6 * em, wxALIGN_CENTER_HORIZONTAL, 0));
    m_objects_model->SetOverrideCountFunction([](const wxDataViewItem &item)
                                              { return ObjectSettings::override_count(item); });

    // Set fixed column widths - these never change
    m_print_col_width = 3 * em;
    m_extruder_col_width = 9 * em; // Reduced to give more space to Name column
    m_editing_col_width = 6 * em;

    GetColumn(colPrint)->SetWidth(m_print_col_width);
    GetColumn(colExtruder)->SetWidth(m_extruder_col_width);
    GetColumn(colExtruder)->SetHidden(false);
    GetColumn(colEditing)->SetWidth(m_editing_col_width);

    // Set initial Name column width
    int initial_name_width = 15 * em;
    GetColumn(colName)->SetWidth(initial_name_width);

    // Store fixed widths as member for resize calculation
    m_fixed_columns_width = m_print_col_width + m_extruder_col_width + m_editing_col_width;

#ifdef __APPLE__
    // Disable the horizontal scrollbar and fit the columns once the native
    // NSOutlineView is fully set up.  Must re-assert fixed column widths first
    // because NSOutlineView's default LastColumnOnlyAutoresizing may have shrunk
    // the Edit column during initial layout.
    CallAfter(
        [this]()
        {
            DSKY::mac_disable_horizontal_scroll(GetHandle());
            GetColumn(colPrint)->SetWidth(m_print_col_width);
            GetColumn(colExtruder)->SetWidth(m_extruder_col_width);
            GetColumn(colEditing)->SetWidth(m_editing_col_width);
            int name_w = DSKY::mac_get_outlineview_name_width(GetHandle());
            if (name_w > 0)
                GetColumn(colName)->SetWidth(name_w);
        });
#endif

    // Bind size event to adjust Name column width dynamically
    Bind(wxEVT_SIZE,
         [this](wxSizeEvent &evt)
         {
             evt.Skip();
             CallAfter(
                 [this]()
                 {
                     int em = wxGetApp().em_unit();
#ifdef __APPLE__
                     // Re-assert fixed column widths (NSOutlineView's autoresizing
                     // may have changed them), then measure available width from the actual
                     // NSOutlineView and set Name via wxWidgets so both sides stay in sync.
                     GetColumn(colPrint)->SetWidth(m_print_col_width);
                     GetColumn(colExtruder)->SetWidth(m_extruder_col_width);
                     GetColumn(colEditing)->SetWidth(m_editing_col_width);
                     int name_w = DSKY::mac_get_outlineview_name_width(GetHandle());
                     if (name_w > 5 * em)
                     {
                         int cur = GetColumn(colName)->GetWidth();
                         if (std::abs(name_w - cur) > em)
                             GetColumn(colName)->SetWidth(name_w);
                     }
#else
                     int client_width = GetClientSize().GetWidth();
                     if (client_width < 5 * em)
                         return;

                     // Calculate Name column width to fill remaining space
                     int name_width = client_width - m_fixed_columns_width - 2 * em; // 2em buffer
                     if (name_width > 5 * em)
                     {
                         int current_name_width = GetColumn(colName)->GetWidth();
                         // Only update if significantly different to avoid loops
                         if (std::abs(name_width - current_name_width) > em)
                             GetColumn(colName)->SetWidth(name_width);
                     }
#endif
                 });
         });
}

void ObjectList::get_selected_item_indexes(int &obj_idx, int &vol_idx,
                                           const wxDataViewItem &input_item /* = wxDataViewItem(nullptr)*/)
{
    const wxDataViewItem item = input_item == wxDataViewItem(nullptr) ? GetSelection() : input_item;

    if (!item)
    {
        obj_idx = vol_idx = -1;
        return;
    }

    const ItemType type = m_objects_model->GetItemType(item);

    obj_idx = type & itObject   ? m_objects_model->GetIdByItem(item)
              : type & itVolume ? m_objects_model->GetIdByItem(m_objects_model->GetTopParent(item))
                                : -1;

    vol_idx = type & itVolume ? m_objects_model->GetVolumeIdByItem(item) : -1;
}

void ObjectList::get_selection_indexes(std::vector<int> &obj_idxs, std::vector<int> &vol_idxs)
{
    wxDataViewItemArray sels;
    GetSelections(sels);
    if (sels.IsEmpty())
        return;

    if (m_objects_model->GetItemType(sels[0]) & itVolume ||
        (sels.Count() == 1 && m_objects_model->GetItemType(m_objects_model->GetParent(sels[0])) & itVolume))
    {
        for (wxDataViewItem item : sels)
        {
            obj_idxs.emplace_back(m_objects_model->GetIdByItem(m_objects_model->GetTopParent(item)));

            if (sels.Count() == 1 && m_objects_model->GetItemType(m_objects_model->GetParent(item)) & itVolume)
                item = m_objects_model->GetParent(item);

            assert(m_objects_model->GetItemType(item) & itVolume);
            vol_idxs.emplace_back(m_objects_model->GetVolumeIdByItem(item));
        }
    }
    else
    {
        for (wxDataViewItem item : sels)
        {
            const ItemType type = m_objects_model->GetItemType(item);
            obj_idxs.emplace_back(type & itObject ? m_objects_model->GetIdByItem(item)
                                                  : m_objects_model->GetIdByItem(m_objects_model->GetTopParent(item)));
        }
    }

    std::sort(obj_idxs.begin(), obj_idxs.end(), std::less<int>());
    obj_idxs.erase(std::unique(obj_idxs.begin(), obj_idxs.end()), obj_idxs.end());
}

int ObjectList::get_repaired_errors_count(const int obj_idx, const int vol_idx /*= -1*/) const
{
    return obj_idx >= 0 ? ModelProcessing::get_repaired_errors_count(object(obj_idx), vol_idx) : 0;
}

static std::string get_warning_icon_name(const TriangleMeshStats &stats)
{
    return stats.manifold() ? (stats.repaired() ? "exclamation_manifold" : "") : "exclamation";
}

MeshErrorsInfo ObjectList::get_mesh_errors_info(const int obj_idx, const int vol_idx /*= -1*/,
                                                wxString *sidebar_info /*= nullptr*/) const
{
    if (obj_idx < 0)
        return {{}, {}}; // hide tooltip

    const ModelObject *object = (*m_objects)[obj_idx];
    if (vol_idx != -1 && vol_idx >= int(object->volumes.size()))
    {
        if (sidebar_info)
            *sidebar_info = _L("Invalid object part index") + " ";
        return {{}, {}}; // hide tooltip
    }

    const TriangleMeshStats &stats = vol_idx == -1 ? ModelProcessing::get_object_mesh_stats((*m_objects)[obj_idx])
                                                   : (*m_objects)[obj_idx]->volumes[vol_idx]->mesh().stats();

    if (!stats.repaired() && stats.manifold())
    {
        if (sidebar_info)
            *sidebar_info = _L("No errors detected");
        return {{}, {}}; // hide tooltip
    }

    wxString tooltip, auto_repaired_info, remaining_info;

    // Create tooltip string, if there are errors
    if (stats.repaired())
    {
        const int errors = get_repaired_errors_count(obj_idx, vol_idx);
        auto_repaired_info = format_wxstr(_L_PLURAL("Auto-repaired %1$d error", "Auto-repaired %1$d errors", errors),
                                          errors);
        tooltip += auto_repaired_info + ":\n";

        const RepairedMeshErrors &repaired = stats.repaired_errors;

        if (repaired.degenerate_facets > 0)
            tooltip += "\t" +
                       format_wxstr(_L_PLURAL("%1$d degenerate facet", "%1$d degenerate facets",
                                              repaired.degenerate_facets),
                                    repaired.degenerate_facets) +
                       "\n";
        if (repaired.edges_fixed > 0)
            tooltip += "\t" +
                       format_wxstr(_L_PLURAL("%1$d edge fixed", "%1$d edges fixed", repaired.edges_fixed),
                                    repaired.edges_fixed) +
                       "\n";
        if (repaired.facets_removed > 0)
            tooltip += "\t" +
                       format_wxstr(_L_PLURAL("%1$d facet removed", "%1$d facets removed", repaired.facets_removed),
                                    repaired.facets_removed) +
                       "\n";
        if (repaired.facets_reversed > 0)
            tooltip += "\t" +
                       format_wxstr(_L_PLURAL("%1$d facet reversed", "%1$d facets reversed", repaired.facets_reversed),
                                    repaired.facets_reversed) +
                       "\n";
        if (repaired.backwards_edges > 0)
            tooltip += "\t" +
                       format_wxstr(_L_PLURAL("%1$d backward edge", "%1$d backward edges", repaired.backwards_edges),
                                    repaired.backwards_edges) +
                       "\n";
    }
    if (!stats.manifold())
    {
        remaining_info = format_wxstr(_L_PLURAL("%1$d open edge", "%1$d open edges", stats.open_edges),
                                      stats.open_edges);

        tooltip += _L("Remaining errors") + ":\n";
        tooltip += "\t" +
                   format_wxstr(_L_PLURAL("%1$d open edge", "%1$d open edges", stats.open_edges), stats.open_edges) +
                   "\n";
    }

    if (sidebar_info)
        *sidebar_info = stats.manifold() ? auto_repaired_info
                                         : (remaining_info + (stats.repaired() ? ("\n" + auto_repaired_info) : ""));

    if (is_windows10() && !sidebar_info)
        tooltip += "\n" + _L("Right button click the icon to fix STL by Windows repair algorithm");

    return {tooltip, get_warning_icon_name(stats)};
}

MeshErrorsInfo ObjectList::get_mesh_errors_info(wxString *sidebar_info /*= nullptr*/)
{
    wxDataViewItem item = GetSelection();
    if (!item)
        return {"", ""};

    int obj_idx, vol_idx;
    get_selected_item_indexes(obj_idx, vol_idx);

    if (obj_idx < 0)
    { // child of ObjectItem is selected
        if (sidebar_info)
            obj_idx = m_objects_model->GetObjectIdByItem(item);
        else
            return {"", ""};
    }
    assert(obj_idx >= 0);

    return get_mesh_errors_info(obj_idx, vol_idx, sidebar_info);
}

void ObjectList::set_tooltip_for_item(const wxPoint &pt)
{
    wxDataViewItem item;
    wxDataViewColumn *col = nullptr;
    HitTest(pt, item, col);

    /* GetMainWindow() return window, associated with wxDataViewCtrl.
     * And for this window we should to set tooltips.
     * Just this->SetToolTip(tooltip) => has no effect.
     */
    // Every SetToolTip re-creates the native tooltip, which redraws it under a moving pointer,
    // so the text is only set when the cell under the pointer changes it.
    const wxString tooltip = cell_tooltip(item, col, pt.x);
    if (tooltip != GetMainWindow()->GetToolTipText())
        GetMainWindow()->SetToolTip(tooltip);
}

wxString ObjectList::cell_tooltip(const wxDataViewItem &item, const wxDataViewColumn *col, int x)
{
    if (!item.IsOk() || col == nullptr || GetSelectedItemsCount() > 1)
        return {};

    wxString tooltip;

    if (col->GetTitle() == _L("Overrides"))
    {
        OverrideScope scope;
        if (ObjectSettings::scope_of(item, scope))
        {
            const int count = ObjectSettings::override_count(item);
            tooltip = count > 0 ? format_wxstr(_L_PLURAL("%1% override", "%1% overrides", count), count)
                                : _L("Open the overrides for this item");
        }
    }
    else if (col->GetTitle() == " ")
#ifdef __WXOSX__
        tooltip = _(L("Right button click the icon to change the object printable property"));
#else
        tooltip = _(L("Click the icon to change the object printable property"));
#endif //__WXMSW__
    else if (col->GetTitle() == _("Name") && (x >= 2 * wxGetApp().em_unit() && x <= 4 * wxGetApp().em_unit()))
    {
        if (const ItemType type = m_objects_model->GetItemType(item); type & (itObject | itVolume))
        {
            int obj_idx = m_objects_model->GetObjectIdByItem(item);
            int vol_idx = type & itVolume ? m_objects_model->GetVolumeIdByItem(item) : -1;
            tooltip = get_mesh_errors_info(obj_idx, vol_idx).tooltip;
        }
    }

    return tooltip;
}

#ifdef __WXOSX__
void ObjectList::show_hover_tooltip()
{
    const wxPoint pt = this->get_mouse_position_in_control();
    wxDataViewItem item;
    wxDataViewColumn *col = nullptr;
    HitTest(pt, item, col);
    if (!(item.IsOk() && item == m_hover_item && col == m_hover_column))
        return; // the pointer moved on before the delay ran out

    const wxString text = cell_tooltip(item, col, pt.x);
    if (text.empty())
        return;

    // Below and to the right of the pointer, where the system puts its tooltips.
    const int em = wxGetApp().em_unit();
    mac_tooltip_show(text, wxGetMousePosition() + wxPoint(em, em * 3 / 2));
}

void ObjectList::hide_hover_tooltip()
{
    m_tooltip_timer.Stop();
    mac_tooltip_hide();
}
#endif

int ObjectList::get_selected_obj_idx() const
{
    if (GetSelectedItemsCount() == 1)
        return m_objects_model->GetIdByItem(m_objects_model->GetTopParent(GetSelection()));

    return -1;
}

ModelConfig &ObjectList::get_item_config(const wxDataViewItem &item) const
{
    assert(item);
    const ItemType type = m_objects_model->GetItemType(item);

    const int obj_idx = m_objects_model->GetObjectIdByItem(item);
    const int vol_idx = type & itVolume ? m_objects_model->GetVolumeIdByItem(item) : -1;

    assert(obj_idx >= 0 || ((type & itVolume) && vol_idx >= 0));
    return type & itVolume  ? (*m_objects)[obj_idx]->volumes[vol_idx]->config
           : type & itLayer ? (*m_objects)[obj_idx]->layer_config_ranges[m_objects_model->GetLayerRangeByItem(item)]
                            : (*m_objects)[obj_idx]->config;
}

void ObjectList::update_extruder_values_for_items(const size_t max_extruder)
{
    for (size_t i = 0; i < m_objects->size(); ++i)
    {
        wxDataViewItem item = m_objects_model->GetItemById(i);
        if (!item)
            continue;

        // A missing key, 0 and an extruder the printer no longer has all read "default"
        auto column_text = [max_extruder](const ModelConfig &config)
        {
            const int extruder = config.has("extruder") ? config.extruder() : 0;
            return (extruder <= 0 || size_t(extruder) > max_extruder) ? wxString(_L("default"))
                                                                      : wxString::Format("%d", extruder);
        };

        auto object = (*m_objects)[i];
        m_objects_model->SetExtruder(column_text(object->config), item);

        if (object->volumes.size() > 1)
        {
            for (size_t id = 0; id < object->volumes.size(); id++)
            {
                item = m_objects_model->GetItemByVolumeId(i, id);
                if (!item)
                    continue;
                m_objects_model->SetExtruder(column_text(object->volumes[id]->config), item);
            }
        }
    }
}

void ObjectList::update_objects_list_extruder_column(size_t extruders_count)
{
    m_prevent_update_extruder_in_config = true;

    if (m_objects && extruders_count > 1)
        update_extruder_values_for_items(extruders_count);

    update_extruder_colors();

    // set show/hide for this column
    set_extruder_column_hidden(extruders_count <= 1);
    GetColumn(colEditing)->SetWidth(m_editing_col_width);

    m_prevent_update_extruder_in_config = false;
}

void ObjectList::update_extruder_colors()
{
    m_objects_model->UpdateColumValues(colExtruder);
}

void ObjectList::set_extruder_column_hidden(const bool hide) const
{
    // Force column always visible for now
    GetColumn(colExtruder)->SetHidden(false);
}

void ObjectList::update_extruder_in_config(const wxDataViewItem &item)
{
    if (m_prevent_update_extruder_in_config)
        return;

    // Refused while a calibration test is open: the column shows the extruder the item's config holds again
    if (wxGetApp().plater()->calibration_refuses("extruder_column"))
    {
        if (item.IsOk() && (m_objects_model->GetItemType(item) & (itObject | itVolume | itLayer)))
        {
            const ModelConfig &config = get_item_config(item);
            const int extruder = config.has("extruder") ? config.extruder() : 0;
            m_objects_model->SetExtruder(extruder <= 0 ? wxString(_L("default")) : wxString::Format("%d", extruder),
                                         item);
        }
        return;
    }

    const ItemType item_type = m_objects_model->GetItemType(item);
    if (item_type & itObject)
    {
        const int obj_idx = m_objects_model->GetIdByItem(item);
        m_config = &(*m_objects)[obj_idx]->config;
    }
    else
    {
        const int obj_idx = m_objects_model->GetIdByItem(m_objects_model->GetTopParent(item));
        if (item_type & itVolume)
        {
            const int volume_id = m_objects_model->GetVolumeIdByItem(item);
            if (obj_idx < 0 || volume_id < 0)
                return;
            m_config = &(*m_objects)[obj_idx]->volumes[volume_id]->config;
        }
        else if (item_type & itLayer)
            m_config = &get_item_config(item);
    }

    if (!m_config)
        return;

    take_extruder_snapshot(_(L("Change Extruder")), item);

    const int extruder = m_objects_model->GetExtruderNumber(item);
    m_config->set_key_value("extruder", new ConfigOptionInt(extruder));

    // update scene
    wxGetApp().plater()->update();
}

static wxString get_item_name(const std::string &name, const bool is_text_volume)
{
    return (is_text_volume ? _L("Text") + " - " : "") + from_u8(name);
}

void ObjectList::update_name_in_model(const wxDataViewItem &item) const
{
    // Refused while a calibration test is open: the item shows the model's name again
    if (wxGetApp().plater()->calibration_refuses("rename"))
    {
        if (const ModelObject *obj = object(m_objects_model->GetObjectIdByItem(item)))
        {
            const int vol_idx = m_objects_model->GetVolumeIdByItem(item);
            if (m_objects_model->GetItemType(item) & itObject)
                m_objects_model->SetName(get_item_name(obj->name, obj->is_text()), item);
            else if (vol_idx >= 0 && size_t(vol_idx) < obj->volumes.size())
                m_objects_model->SetName(get_item_name(obj->volumes[vol_idx]->name, obj->volumes[vol_idx]->is_text()),
                                         item);
        }
        return;
    }

    const int obj_idx = m_objects_model->GetObjectIdByItem(item);
    if (obj_idx < 0)
        return;
    const int volume_id = m_objects_model->GetVolumeIdByItem(item);

    take_snapshot(volume_id < 0 ? _(L("Rename Object")) : _(L("Rename Sub-object")));

    ModelObject *obj = object(obj_idx);
    if (m_objects_model->GetItemType(item) & itObject)
    {
        obj->name = into_u8(m_objects_model->GetName(item));
        // if object has just one volume, rename this volume too
        if (obj->is_text())
        {
            obj->volumes[0]->name = obj->name;
            //update object name with text marker in ObjectList
            m_objects_model->SetName(get_item_name(obj->name, true), item);
        }
        // Renaming an object should invalidate gcode export - schedule Print::apply call.
        wxGetApp().plater()->schedule_background_process();
        return;
    }

    if (volume_id < 0)
        return;

    // Renaming of the text volume is suppressed
    // So, revert the name in object list
    if (obj->volumes[volume_id]->is_text())
    {
        m_objects_model->SetName(get_item_name(obj->volumes[volume_id]->name, true), item);
        return;
    }
    obj->volumes[volume_id]->name = into_u8(m_objects_model->GetName(item));
}

void ObjectList::update_name_in_list(int obj_idx, int vol_idx) const
{
    if (obj_idx < 0)
        return;
    wxDataViewItem item = GetSelection();
    auto type = m_objects_model->GetItemType(item);
    if (!item || !(type & (itVolume | itObject)))
        return;

    ModelObject *obj = object(obj_idx);
    const bool is_text_volume = type == itVolume ? obj->volumes[vol_idx]->is_text() : obj->is_text();
    const wxString new_name = get_item_name(object(obj_idx)->volumes[vol_idx]->name, is_text_volume);

    if (new_name.IsEmpty() || m_objects_model->GetName(item) == new_name)
        return;

    m_objects_model->SetName(new_name, item);

    // if object has just one volume, rename object too
    if (obj->volumes.size() == 1)
        obj->name = obj->volumes.front()->name;
}

void ObjectList::selection_changed()
{
    if (m_prevent_list_events)
        return;

    fix_multiselection_conflicts();

    fix_cut_selection();

    // update object selection on Plater
    if (!m_prevent_canvas_selection_update)
        update_selections_on_canvas();

    // to update the toolbar and info sizer
    if (!GetSelection() || m_objects_model->GetItemType(GetSelection()) == itObject)
    {
        auto event = SimpleEvent(EVT_OBJ_LIST_OBJECT_SELECT);
        event.SetEventObject(this);
        wxPostEvent(this, event);
    }

    if (const wxDataViewItem item = GetSelection())
    {
        const ItemType type = m_objects_model->GetItemType(item);
        // to correct visual hints for layers editing on the Scene
        if (type & (itLayer | itLayerRoot))
        {
            wxGetApp().obj_layers()->reset_selection();

            if (type & itLayerRoot)
                wxGetApp().plater()->canvas3D()->handle_sidebar_focus_event("", false);
            else
            {
                wxGetApp().obj_layers()->set_selectable_range(m_objects_model->GetLayerRangeByItem(item));
                wxGetApp().obj_layers()->update_scene_from_editor_selection();
            }
        }
    }

    part_selection_changed();
}

void ObjectList::copy_layers_to_clipboard()
{
    wxDataViewItemArray sel_layers;
    GetSelections(sel_layers);

    const int obj_idx = m_objects_model->GetObjectIdByItem(sel_layers.front());
    if (obj_idx < 0 || (int) m_objects->size() <= obj_idx)
        return;

    const t_layer_config_ranges &ranges = object(obj_idx)->layer_config_ranges;
    t_layer_config_ranges &cache_ranges = m_clipboard.get_ranges_cache();

    if (sel_layers.Count() == 1 && m_objects_model->GetItemType(sel_layers.front()) & itLayerRoot)
    {
        cache_ranges.clear();
        cache_ranges = ranges;
        return;
    }

    for (const auto &layer_item : sel_layers)
        if (m_objects_model->GetItemType(layer_item) & itLayer)
        {
            auto range = m_objects_model->GetLayerRangeByItem(layer_item);
            auto it = ranges.find(range);
            if (it != ranges.end())
                cache_ranges[it->first] = it->second;
        }
}

void ObjectList::paste_layers_into_list()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("paste_layers"))
        return;

    const int obj_idx = m_objects_model->GetObjectIdByItem(GetSelection());
    t_layer_config_ranges &cache_ranges = m_clipboard.get_ranges_cache();

    if (obj_idx < 0 || (int) m_objects->size() <= obj_idx || cache_ranges.empty())
        return;

    const wxDataViewItem object_item = m_objects_model->GetItemById(obj_idx);
    wxDataViewItem layers_item = m_objects_model->GetLayerRootItem(object_item);
    if (layers_item)
        m_objects_model->Delete(layers_item);

    t_layer_config_ranges &ranges = object(obj_idx)->layer_config_ranges;

    // and create Layer item(s) according to the layer_config_ranges
    for (const auto &range : cache_ranges)
        ranges.emplace(range);

    layers_item = add_layer_root_item(object_item);

    changed_object(obj_idx);

    select_item(layers_item);
#ifndef __WXOSX__
    selection_changed();
#endif //no __WXOSX__
}

void ObjectList::paste_volumes_into_list(int obj_idx, const ModelVolumePtrs &volumes)
{
    if ((obj_idx < 0) || ((int) m_objects->size() <= obj_idx))
        return;

    if (volumes.empty())
        return;

    wxDataViewItemArray items = reorder_volumes_and_get_selection(
        obj_idx, [volumes](const ModelVolume *volume)
        { return std::find(volumes.begin(), volumes.end(), volume) != volumes.end(); });
    if (items.size() > 1)
    {
        m_selection_mode = smVolume;
        m_last_selected_item = wxDataViewItem(nullptr);
    }

    select_items(items);
    selection_changed();
}

void ObjectList::paste_objects_into_list(const std::vector<size_t> &object_idxs)
{
    if (object_idxs.empty())
        return;

    wxDataViewItemArray items;
    for (const size_t object : object_idxs)
    {
        add_object_to_list(object, false);
        items.Add(m_objects_model->GetItemById(object));
    }

    wxGetApp().plater()->changed_objects(object_idxs);

    select_items(items);
    selection_changed();
}

#ifdef __WXOSX__
/*
void ObjectList::OnChar(wxKeyEvent& event)
{
    if (event.GetKeyCode() == WXK_BACK){
        remove();
    }
    else if (wxGetKeyState(wxKeyCode('A')) && wxGetKeyState(WXK_SHIFT))
        select_item_all_children();

    event.Skip();
}
*/
#endif /* __WXOSX__ */

void ObjectList::OnContextMenu(wxDataViewEvent &evt)
{
    // The mouse position returned by get_mouse_position_in_control() here is the one at the time the mouse button is released (mouse up event)
    wxPoint mouse_pos = this->get_mouse_position_in_control();

    // Do not show the context menu if the user pressed the right mouse button on the 3D scene and released it on the objects list
    GLCanvas3D *canvas = wxGetApp().plater()->canvas3D();
    bool evt_context_menu = (canvas != nullptr) ? !canvas->is_mouse_dragging() : true;
    //    if (!evt_context_menu)
    //        canvas->mouse_up_cleanup();

    list_manipulation(mouse_pos, evt_context_menu);
}

void ObjectList::list_manipulation(const wxPoint &mouse_pos, bool evt_context_menu /* = false*/)
{
    // Interesting fact: when mouse_pos.x < 0, HitTest(mouse_pos, item, col) returns item = null, but column = last column.
    // So, when mouse was moved to scene immediately after clicking in ObjectList, in the scene will be shown context menu for the Editing column.
    // Fix for context menu issue
    if (mouse_pos.x < 0)
        return;

    wxDataViewItem item;
    wxDataViewColumn *col = nullptr;
    HitTest(mouse_pos, item, col);

    if (m_extruder_editor)
        m_extruder_editor->Hide();

    /* Note: Under OSX right click doesn't send "selection changed" event.
     * It means that Selection() will be return still previously selected item.
     * Thus under OSX we should force UnselectAll(), when item and col are nullptr,
     * and select new item otherwise.
     */

    if (!item)
    {
        if (col == nullptr)
        {
            if (wxOSX)
                UnselectAll();
            else if (!evt_context_menu)
                // Case, when last item was deleted and under GTK was called wxEVT_DATAVIEW_SELECTION_CHANGED,
                // which invoked next list_manipulation(false)
                return;
        }

        if (evt_context_menu)
        {
            show_context_menu(evt_context_menu);
            return;
        }
    }

    if (wxOSX && item && col)
    {
        wxDataViewItemArray sels;
        GetSelections(sels);
        bool is_selection_changed = true;
        for (const auto &sel_item : sels)
            if (sel_item == item)
            {
                // item is one oth the already selected items, so resection is no needed
                is_selection_changed = false;
                break;
            }
        if (is_selection_changed)
        {
            UnselectAll();
            Select(item);
        }
    }

    if (col != nullptr)
    {
        const wxString title = col->GetTitle();
        if (title == " ")
            toggle_printable_state();
        else if (title == _L("Overrides"))
        {
            // A left click opens the override panel from the mouse-up handler; the context menu
            // stays on the right button
            if (evt_context_menu)
                show_context_menu(evt_context_menu);
#ifdef __WXOSX__
            else
                open_overrides(item);
#endif
        }
        else if (title == _("Name"))
        {
            if (is_windows10() && m_objects_model->HasWarningIcon(item) && mouse_pos.x > 2 * wxGetApp().em_unit() &&
                mouse_pos.x < 4 * wxGetApp().em_unit())
                fix_through_winsdk();
            else if (evt_context_menu)
                show_context_menu(evt_context_menu); // show context menu for "Name" column too
        }
        // workaround for extruder editing under OSX
        else if (wxOSX && evt_context_menu && title == _("Extruder"))
            extruder_editing();
    }
}

void ObjectList::show_context_menu(const bool evt_context_menu)
{
    wxMenu *menu{nullptr};
    Plater *plater = wxGetApp().plater();

    if (multiple_selection())
    {
        if (selected_instances_of_same_object())
            menu = plater->instance_menu();
        else
            menu = plater->multi_selection_menu();
    }
    else
    {
        const auto item = GetSelection();
        if (item)
        {
            const ItemType type = m_objects_model->GetItemType(item);
            if (!(type & (itObject | itVolume | itLayer | itInstance)))
                return;
            if (type & itVolume)
            {
                int obj_idx, vol_idx;
                get_selected_item_indexes(obj_idx, vol_idx, item);
                if (obj_idx < 0 || vol_idx < 0)
                    return;
                const ModelVolume *volume = object(obj_idx)->volumes[vol_idx];

                menu = volume->is_text()  ? plater->text_part_menu()
                       : volume->is_svg() ? plater->svg_part_menu()
                                          : plater->part_menu();
            }
            else
                // A layer range has no menu of its own: its settings are the override panel's
                menu = type & itInstance ? plater->instance_menu()
                       : type & itLayer  ? static_cast<wxMenu *>(nullptr)
                                         : plater->object_menu();
        }
        else if (evt_context_menu)
            menu = plater->default_menu();
    }

    if (menu)
        // Show at the cursor. Plater::PopupMenu() expects Plater-client coordinates (it converts
        // back to screen internally); passing no position defaults to the top-left corner.
        plater->PopupMenu(menu, plater->ScreenToClient(wxGetMousePosition()));
}

void ObjectList::extruder_editing()
{
    wxDataViewItem item = GetSelection();
    if (!item || !(m_objects_model->GetItemType(item) & (itVolume | itObject | itLayer)))
        return;

    wxRect rect = this->GetItemRect(item, GetColumn(colExtruder));
    wxPoint pos = rect.GetPosition();
    // DPI-scaled position offset
    int em = wxGetApp().em_unit();
    pos.y -= (em * 4) / 10;
    wxSize size = rect.GetSize();
    size.SetWidth(size.GetWidth() + (em * 8) / 10);

    apply_extruder_selector(&m_extruder_editor, this, L("default"), pos, size);

    m_extruder_editor->SetSelection(m_objects_model->GetExtruderNumber(item));
    m_extruder_editor->Show();

    auto set_extruder = [this]()
    {
        wxDataViewItem item = GetSelection();
        if (!item)
            return;

        const int selection = m_extruder_editor->GetSelection();
        if (selection >= 0)
            m_objects_model->SetExtruder(m_extruder_editor->GetString(selection), item);

        m_extruder_editor->Hide();
        update_extruder_in_config(item);
        Refresh();
    };

    // to avoid event propagation to other sidebar items
    m_extruder_editor->Bind(wxEVT_COMBOBOX,
                            [set_extruder](wxCommandEvent &evt)
                            {
                                set_extruder();
                                evt.StopPropagation();
                            });
}

void ObjectList::copy()
{
    wxGetApp().plater()->canvas3D()->event_poster()->postEvent(CanvasEventType::ToolbarCopy);
}

void ObjectList::paste()
{
    wxGetApp().plater()->canvas3D()->event_poster()->postEvent(CanvasEventType::ToolbarPaste);
}

bool ObjectList::copy_to_clipboard()
{
    wxDataViewItemArray sels;
    GetSelections(sels);
    if (sels.IsEmpty())
        return false;
    ItemType type = m_objects_model->GetItemType(sels.front());
    if (!(type & (itLayer | itLayerRoot)))
    {
        m_clipboard.reset();
        return false;
    }

    copy_layers_to_clipboard();

    m_clipboard.set_type(type);
    return true;
}

bool ObjectList::paste_from_clipboard()
{
    if (!(m_clipboard.get_type() & (itLayer | itLayerRoot)))
    {
        m_clipboard.reset();
        return false;
    }

    paste_layers_into_list();

    return true;
}

void ObjectList::undo()
{
    wxGetApp().plater()->undo();
}

void ObjectList::redo()
{
    wxGetApp().plater()->redo();
}

void ObjectList::increase_instances()
{
    wxGetApp().plater()->increase_instances(1);
}

void ObjectList::decrease_instances()
{
    wxGetApp().plater()->decrease_instances(1);
}

#ifndef __WXOSX__
void ObjectList::key_event(wxKeyEvent &event)
{
    if (event.GetKeyCode() == WXK_TAB)
        Navigate(event.ShiftDown() ? wxNavigationKeyEvent::IsBackward : wxNavigationKeyEvent::IsForward);
    else if (event.GetKeyCode() == WXK_DELETE || event.GetKeyCode() == WXK_BACK)
    {
        // Let an active gizmo (e.g. Measure) consume Delete first so it is not deleting the object.
        if (!wxGetApp().plater()->canvas3D()->get_gizmos_manager().process_delete_key())
            remove();
    }
    else if (event.GetKeyCode() == WXK_F5)
        wxGetApp().plater()->reload_all_from_disk();
    else if (wxGetKeyState(wxKeyCode('A')) && wxGetKeyState(WXK_CONTROL /*WXK_SHIFT*/))
        select_item_all_children();
    else if (wxGetKeyState(wxKeyCode('C')) && wxGetKeyState(WXK_CONTROL))
        copy();
    else if (wxGetKeyState(wxKeyCode('V')) && wxGetKeyState(WXK_CONTROL))
        paste();
    else if (wxGetKeyState(wxKeyCode('Y')) && wxGetKeyState(WXK_CONTROL))
        redo();
    else if (wxGetKeyState(wxKeyCode('Z')) && wxGetKeyState(WXK_CONTROL))
        undo();
    else if (event.GetUnicodeKey() == '+')
        increase_instances();
    else if (event.GetUnicodeKey() == '-')
        decrease_instances();
    else if (event.GetUnicodeKey() == 'p')
        toggle_printable_state();
    else if (extruders_count() > 1)
    {
        std::vector<wxChar> numbers = {'0', '1', '2', '3', '4', '5', '6', '7', '8', '9'};
        wxChar key_char = event.GetUnicodeKey();
        if (std::find(numbers.begin(), numbers.end(), key_char) != numbers.end())
        {
            long extruder_number;
            if (wxNumberFormatter::FromString(wxString(key_char), &extruder_number) &&
                extruders_count() >= extruder_number)
                set_extruder_for_selected_items(int(extruder_number));
        }
        else
            event.Skip();
    }
    else
        event.Skip();
}
#endif /* __WXOSX__ */

void ObjectList::OnBeginDrag(wxDataViewEvent &event)
{
#ifdef __WXMSW__
    if (!m_mouse_left_down)
    {
        event.Veto();
        return;
    }
    // Invalidate LeftDown flag emmidiately to avoid its unexpected using next time.
    m_mouse_left_down = false;
#endif // __WXMSW__

    // Refused while a calibration test is open: its objects and volumes keep their order
    if (wxGetApp().plater()->calibration_refuses("list_drag"))
    {
        event.Veto();
        return;
    }

    if (m_is_editing_started)
        m_is_editing_started = false;
#ifdef __WXGTK__
    const auto renderer = dynamic_cast<BitmapTextRenderer *>(GetColumn(colName)->GetRenderer());
    renderer->FinishEditing();
#endif

    const wxDataViewItem item(event.GetItem());

    const bool mult_sel = multiple_selection();

    if ((mult_sel && !selected_instances_of_same_object()) || (!mult_sel && (GetSelection() != item)))
    {
        event.Veto();
        return;
    }

    const ItemType &type = m_objects_model->GetItemType(item);
    if (!(type & (itVolume | itObject | itInstance)))
    {
        event.Veto();
        return;
    }

    if (mult_sel)
    {
        m_dragged_data.init(m_objects_model->GetObjectIdByItem(item), type);
        std::set<int> &sub_obj_idxs = m_dragged_data.inst_idxs();
        wxDataViewItemArray sels;
        GetSelections(sels);
        for (auto sel : sels)
            sub_obj_idxs.insert(m_objects_model->GetInstanceIdByItem(sel));
    }
    else if (type & itObject)
        m_dragged_data.init(m_objects_model->GetIdByItem(item), type);
    else
        m_dragged_data.init(m_objects_model->GetObjectIdByItem(item),
                            type & itVolume ? m_objects_model->GetVolumeIdByItem(item)
                                            : m_objects_model->GetInstanceIdByItem(item),
                            type);

    /* Under GTK, DnD requires to the wxTextDataObject been initialized with some valid value,
     * so set some nonempty string
     */
    wxTextDataObject *obj = new wxTextDataObject;
    obj->SetText(mult_sel ? "SomeText" : m_objects_model->GetItemName(item)); //it's needed for GTK

    event.SetDataObject(obj);
    event.SetDragFlags(wxDrag_DefaultMove); // allows both copy and move;
}

bool ObjectList::can_drop(const wxDataViewItem &item) const
{
    // move instance(s) or object on "empty place" of ObjectList
    if ((m_dragged_data.type() & (itInstance | itObject)) && !item.IsOk())
        return true;

    // type of moved item should be the same as a "destination" item
    if (!item.IsOk() || !(m_dragged_data.type() & (itVolume | itObject)) ||
        m_objects_model->GetItemType(item) != m_dragged_data.type())
        return false;

    // move volumes inside one object only
    if (m_dragged_data.type() & itVolume)
    {
        if (m_dragged_data.obj_idx() != m_objects_model->GetObjectIdByItem(item))
            return false;
        wxDataViewItem dragged_item = m_objects_model->GetItemByVolumeId(m_dragged_data.obj_idx(),
                                                                         m_dragged_data.sub_obj_idx());
        if (!dragged_item)
            return false;
        ModelVolumeType item_v_type = m_objects_model->GetVolumeType(item);
        ModelVolumeType dragged_item_v_type = m_objects_model->GetVolumeType(dragged_item);

        if (dragged_item_v_type == item_v_type && dragged_item_v_type != ModelVolumeType::MODEL_PART)
            return true;
        if ((wxGetApp().app_config->get_bool("order_volumes") &&
             dragged_item_v_type != item_v_type) ||          // we can't reorder volumes outside of types
            item_v_type >= ModelVolumeType::SUPPORT_BLOCKER) // support blockers/enforcers can't change its place
            return false;

        bool only_one_solid_part = true;
        auto &volumes = (*m_objects)[m_dragged_data.obj_idx()]->volumes;
        for (size_t cnt, id = cnt = 0; id < volumes.size() && cnt < 2; id++)
            if (volumes[id]->type() == ModelVolumeType::MODEL_PART)
            {
                if (++cnt > 1)
                    only_one_solid_part = false;
            }

        if (dragged_item_v_type == ModelVolumeType::MODEL_PART)
        {
            if (only_one_solid_part)
                return false;
            return (m_objects_model->GetVolumeIdByItem(item) == 0 ||
                    (m_dragged_data.sub_obj_idx() == 0 && volumes[1]->type() == ModelVolumeType::MODEL_PART) ||
                    (m_dragged_data.sub_obj_idx() != 0 && volumes[0]->type() == ModelVolumeType::MODEL_PART));
        }
        if ((dragged_item_v_type == ModelVolumeType::NEGATIVE_VOLUME ||
             dragged_item_v_type == ModelVolumeType::PARAMETER_MODIFIER))
        {
            if (only_one_solid_part)
                return false;
            return m_objects_model->GetVolumeIdByItem(item) != 0;
        }

        return false;
    }

    return true;
}

void ObjectList::OnDropPossible(wxDataViewEvent &event)
{
    const wxDataViewItem &item = event.GetItem();

    if (!can_drop(item))
        event.Veto();
}

void ObjectList::OnDrop(wxDataViewEvent &event)
{
    const wxDataViewItem &item = event.GetItem();

    if (!can_drop(item))
    {
        event.Veto();
        m_dragged_data.clear();
        return;
    }

    /* Under MSW or OSX, DnD moves an item to the place of another selected item
    * But under GTK, DnD moves an item between another two items.
    * And as a result - call EVT_CHANGE_SELECTION to unselect all items.
    * To prevent such behavior use m_prevent_list_events
    **/
    m_prevent_list_events = true; //it's needed for GTK

    if (m_dragged_data.type() == itInstance)
    {
        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _(L("Instances to Separated Objects")));
        instances_to_separated_object(m_dragged_data.obj_idx(), m_dragged_data.inst_idxs());
        m_dragged_data.clear();
        return;
    }

    take_snapshot(_((m_dragged_data.type() == itVolume) ? L("Volumes in Object reordered") : L("Object reordered")));

    if (m_dragged_data.type() & itVolume)
    {
        int from_volume_id = m_dragged_data.sub_obj_idx();
        int to_volume_id = m_objects_model->GetVolumeIdByItem(item);
        int delta = to_volume_id < from_volume_id ? -1 : 1;

        auto &volumes = (*m_objects)[m_dragged_data.obj_idx()]->volumes;

        int cnt = 0;
        for (int id = from_volume_id; cnt < abs(from_volume_id - to_volume_id); id += delta, cnt++)
            std::swap(volumes[id], volumes[id + delta]);

        select_item(
            m_objects_model->ReorganizeChildren(from_volume_id, to_volume_id, m_objects_model->GetParent(item)));
    }
    else if (m_dragged_data.type() & itObject)
    {
        int from_obj_id = m_dragged_data.obj_idx();
        int to_obj_id = item.IsOk() ? m_objects_model->GetIdByItem(item) : ((int) m_objects->size() - 1);
        int delta = to_obj_id < from_obj_id ? -1 : 1;

        int cnt = 0;
        for (int id = from_obj_id; cnt < abs(from_obj_id - to_obj_id); id += delta, cnt++)
            std::swap((*m_objects)[id], (*m_objects)[id + delta]);

        select_item(m_objects_model->ReorganizeObjects(from_obj_id, to_obj_id));
    }

    changed_object(m_dragged_data.obj_idx());

    m_dragged_data.clear();

    wxGetApp().plater()->set_current_canvas_as_dirty();
}

bool ObjectList::is_instance_or_object_selected()
{
    const Selection &selection = scene_selection();
    return selection.is_single_full_instance() || selection.is_single_full_object();
}

bool ObjectList::is_selected_object_cut()
{
    const Selection &selection = scene_selection();
    int obj_idx = selection.get_object_idx();
    if (obj_idx < 0)
        return false;
    return object(obj_idx)->is_cut();
}

void ObjectList::load_subobject(ModelVolumeType type, bool from_galery /* = false*/)
{
    // Refused while a calibration test is open, before the file dialog
    if (wxGetApp().plater()->calibration_refuses("add_part"))
        return;

    if (type == ModelVolumeType::INVALID && from_galery)
    {
        load_shape_object_from_gallery();
        return;
    }

    wxDataViewItem item = GetSelection();
    // we can add volumes for Object or Instance
    if (!item || !(m_objects_model->GetItemType(item) & (itObject | itInstance)))
        return;
    const int obj_idx = m_objects_model->GetObjectIdByItem(item);

    if (obj_idx < 0)
        return;

    // Get object item, if Instance is selected
    if (m_objects_model->GetItemType(item) & itInstance)
        item = m_objects_model->GetItemById(obj_idx);

    wxArrayString input_files;
    if (from_galery)
    {
        if (wxGetApp().gallery_dialog()->show() != wxID_CLOSE)
            wxGetApp().gallery_dialog()->get_input_files(input_files);
    }
    else
        wxGetApp().import_model(wxGetApp().tab_panel()->GetPage(0), input_files);

    if (input_files.IsEmpty())
        return;

    Plater::CrashActionNote crash_note(crash::Action::AddPart);

    std::vector<ModelVolume *> volumes;
    load_from_files(input_files, *(*m_objects)[obj_idx], volumes, type,
                    (type == ModelVolumeType::MODEL_PART) ? _L("Load Part") : _L("Load Modifier"), from_galery);

    // Every file failed: the object, the list and the undo stack are unchanged
    if (volumes.empty())
        return;

    wxDataViewItemArray items = reorder_volumes_and_get_selection(
        obj_idx, [volumes](const ModelVolume *volume)
        { return std::find(volumes.begin(), volumes.end(), volume) != volumes.end(); });

    if (type == ModelVolumeType::MODEL_PART)
        // update printable state on canvas
        wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_object((size_t) obj_idx);

    if (items.size() > 1)
    {
        m_selection_mode = smVolume;
        m_last_selected_item = wxDataViewItem(nullptr);
    }
    select_items(items);

    selection_changed();
}

void ObjectList::load_from_files(const wxArrayString &input_files, ModelObject &model_object,
                                 std::vector<ModelVolume *> &added_volumes, ModelVolumeType type,
                                 const wxString &snapshot_name, bool from_galery)
{
    wxWindow *parent = wxGetApp().tab_panel()->GetPage(0);

    // A file that fails to load is reported and skipped; the application keeps running and the rest still load
    auto skip_file = [parent](const std::string &input_file, const char *what)
    {
        DBG_COUNT_LOAD("PART_FILE_LOAD_FAILED");
        auto msg = _L("Error!") + " " + input_file + " : " + _(what) + ".";
        show_error(parent, msg);
    };
    bool snapshot_taken = false;

    wxProgressDialog dlg(_L("Loading") + dots, "", 100, wxGetApp().mainframe, wxPD_AUTO_HIDE);
    wxBusyCursor busy;

    const int obj_idx = get_selected_obj_idx();
    if (obj_idx < 0)
        return;

    const Selection &selection = scene_selection();
    assert(obj_idx == selection.get_object_idx());

    /** Any changes of the Object's composition is duplicated for all Object's Instances
      * So, It's enough to take a bounding box of a first selected Instance and calculate Part(generic_subobject) position
      */
    int instance_idx = *selection.get_instance_idxs().begin();
    assert(instance_idx != -1);
    if (instance_idx == -1)
        return;

    // Bounding box of the selected instance in world coordinate system including the translation, without modifiers.
    const BoundingBoxf3 instance_bb = model_object.instance_bounding_box(instance_idx);

    // First (any) GLVolume of the selected instance. They all share the same instance matrix.
    const GLVolume *v = selection.get_first_volume();
    const Geometry::Transformation inst_transform = v->get_instance_transformation();
    const Transform3d inv_inst_transform = inst_transform.get_matrix_no_offset().inverse();
    const Vec3d instance_offset = v->get_instance_offset();

    for (size_t i = 0; i < input_files.size(); ++i)
    {
        const std::string input_file = input_files.Item(i).ToUTF8().data();

        dlg.Update(static_cast<int>(100.0f * static_cast<float>(i) / static_cast<float>(input_files.size())),
                   _L("Loading file") + ": " + from_path(boost::filesystem::path(input_file).filename()));
        dlg.Fit();

        Model model;
        try
        {
            model = FileReader::load_model(input_file);
        }
        catch (std::exception &e)
        {
            skip_file(input_file, e.what());
            continue;
        }

        if (from_galery)
            model.center_instances_around_point(Vec2d::Zero());
        else
        {
            for (auto object : model.objects)
            {
                if (model_object.origin_translation != Vec3d::Zero())
                {
                    object->center_around_origin();
                    const Vec3d delta = model_object.origin_translation - object->origin_translation;
                    for (auto volume : object->volumes)
                    {
                        volume->translate(delta);
                    }
                }
            }
        }

        TriangleMesh mesh = model.mesh();
        // A file with no geometry (a project holding only settings) would add an empty part
        if (mesh.empty())
        {
            skip_file(input_file, L("The supplied file couldn't be read because it's empty"));
            continue;
        }

        // The model is untouched until here, so the snapshot holds the state before the first added part
        if (!snapshot_taken)
        {
            take_snapshot(snapshot_name);
            snapshot_taken = true;
        }

        // Mesh will be centered when loading.
        ModelVolume *new_volume = model_object.add_volume(std::move(mesh), type);
        new_volume->name = boost::filesystem::path(input_file).filename().string();
        // set a default extruder value, since user can't add it manually
        new_volume->config.set_key_value("extruder", new ConfigOptionInt(0));
        // update source data
        new_volume->source.input_file = input_file;
        new_volume->source.object_idx = obj_idx;
        new_volume->source.volume_idx = int(model_object.volumes.size()) - 1;
        if (model.objects.size() == 1 && model.objects.front()->volumes.size() == 1)
            new_volume->source.mesh_offset = model.objects.front()->volumes.front()->source.mesh_offset;

        if (from_galery)
        {
            // Transform the new modifier to be aligned with the print bed.
            new_volume->set_transformation(v->get_instance_transformation().get_matrix_no_offset().inverse());
            const BoundingBoxf3 mesh_bb = new_volume->mesh().bounding_box();
            // Set the modifier position.
            // Translate the new modifier to be pickable: move to the left front corner of the instance's bounding box, lift to print bed.
            const Vec3d offset = Vec3d(instance_bb.max.x(), instance_bb.min.y(), instance_bb.min.z()) +
                                 0.5 * mesh_bb.size() - instance_offset;
            new_volume->set_offset(inv_inst_transform * offset);
        }
        else
            new_volume->set_offset(new_volume->source.mesh_offset - model_object.volumes.front()->source.mesh_offset);

        added_volumes.push_back(new_volume);
    }
}

static TriangleMesh create_mesh(const std::string &type_name, const BoundingBoxf3 &bb)
{
    const double side = wxGetApp().plater()->canvas3D()->get_size_proportional_to_max_bed_size(0.1);

    indexed_triangle_set mesh;
    if (type_name == "Box")
        // Sitting on the print bed, left front front corner at (0, 0).
        mesh = its_make_cube(side, side, side);
    else if (type_name == "Cylinder")
        // Centered around 0, sitting on the print bed.
        // The cylinder has the same volume as the box above.
        mesh = its_make_cylinder(0.564 * side, side);
    else if (type_name == "Sphere")
        // Centered around 0, half the sphere below the print bed, half above.
        // The sphere has the same volume as the box above.
        mesh = its_make_sphere(0.62 * side, PI / 18);
    else if (type_name == "Slab")
        // Sitting on the print bed, left front front corner at (0, 0).
        mesh = its_make_cube(bb.size().x() * 1.5, bb.size().y() * 1.5, bb.size().z() * 0.5);
    return TriangleMesh(mesh);
}

void ObjectList::load_generic_subobject(const std::string &type_name, const ModelVolumeType type)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("add_generic_part"))
        return;

    if (type == ModelVolumeType::INVALID)
    {
        load_shape_object(type_name);
        return;
    }

    const int obj_idx = get_selected_obj_idx();
    if (obj_idx < 0)
        return;

    const Selection &selection = scene_selection();
    assert(obj_idx == selection.get_object_idx());

    /** Any changes of the Object's composition is duplicated for all Object's Instances
      * So, It's enough to take a bounding box of a first selected Instance and calculate Part(generic_subobject) position
      */
    int instance_idx = *selection.get_instance_idxs().begin();
    assert(instance_idx != -1);
    if (instance_idx == -1)
        return;

    Plater::CrashActionNote crash_note(crash::Action::AddPart);
    take_snapshot(_L("Add Generic Subobject"));

    // Selected object
    ModelObject &model_object = *(*m_objects)[obj_idx];
    // Bounding box of the selected instance in world coordinate system including the translation, without modifiers.
    BoundingBoxf3 instance_bb = model_object.instance_bounding_box(instance_idx);

    TriangleMesh mesh = create_mesh(type_name, instance_bb);

    // Mesh will be centered when loading.
    ModelVolume *new_volume = model_object.add_volume(std::move(mesh), type);

    // First (any) GLVolume of the selected instance. They all share the same instance matrix.
    const GLVolume *v = selection.get_first_volume();
    // Transform the new modifier to be aligned with the print bed.
    new_volume->set_transformation(v->get_instance_transformation().get_matrix_no_offset().inverse());
    const BoundingBoxf3 mesh_bb = new_volume->mesh().bounding_box();
    // Set the modifier position.
    Vec3d offset;
    if (type_name == "Slab")
    {
        Vec3d inst_center = instance_bb.center() - v->get_instance_offset();
        // Slab: Lift to print bed and and push to the center of instance
        offset = Vec3d(inst_center.x(), inst_center.y(),
                       0.5 * mesh_bb.size().z() + instance_bb.min.z() - v->get_instance_offset().z());
    }
    else
    {
        // Translate the new modifier to be pickable: move to the left front corner of the instance's bounding box, lift to print bed.
        offset = Vec3d(instance_bb.max.x(), instance_bb.min.y(), instance_bb.min.z()) + 0.5 * mesh_bb.size() -
                 v->get_instance_offset();
    }
    new_volume->set_offset(v->get_instance_transformation().get_matrix_no_offset().inverse() * offset);

    const wxString name = _L("Generic") + "-" + _(type_name);
    new_volume->name = into_u8(name);
    // set a default extruder value, since user can't add it manually
    new_volume->config.set_key_value("extruder", new ConfigOptionInt(0));
    new_volume->source.is_from_builtin_objects = true;

    select_item(
        [this, obj_idx, new_volume]()
        {
            wxDataViewItem sel_item;

            wxDataViewItemArray items = reorder_volumes_and_get_selection(obj_idx,
                                                                          [new_volume](const ModelVolume *volume)
                                                                          { return volume == new_volume; });
            if (!items.IsEmpty())
                sel_item = items.front();

            return sel_item;
        });
    if (type == ModelVolumeType::MODEL_PART)
        // update printable state on canvas
        wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_object((size_t) obj_idx);

    if (model_object.is_cut())
        update_info_items(obj_idx);

    selection_changed();
}

void ObjectList::load_shape_object(const std::string &type_name)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("add_shape"))
        return;

    const Selection &selection = wxGetApp().plater()->canvas3D()->get_selection();
    assert(selection.get_object_idx() == -1); // Add nothing is something is selected on 3DScene
    if (selection.get_object_idx() != -1)
        return;

    Plater::CrashActionNote crash_note(crash::Action::AddPart);
    take_snapshot(_L("Add Shape"));

    // Create mesh
    BoundingBoxf3 bb;
    TriangleMesh mesh = create_mesh(type_name, bb);
    load_mesh_object(mesh, _u8L("Shape") + "-" + into_u8(_(type_name)));
    if (!m_objects->empty())
        m_objects->back()->volumes.front()->source.is_from_builtin_objects = true;
    wxGetApp().mainframe->update_title();
}

void ObjectList::load_shape_object_from_gallery()
{
    // Refused while a calibration test is open, before the gallery
    if (wxGetApp().plater()->calibration_refuses("add_gallery"))
        return;

    if (wxGetApp().plater()->canvas3D()->get_selection().get_object_idx() != -1)
        return; // Add nothing if something is selected on 3DScene

    wxArrayString input_files;
    GalleryDialog *gallery_dlg = wxGetApp().gallery_dialog();
    if (gallery_dlg->show() == wxID_CLOSE)
        return;
    gallery_dlg->get_input_files(input_files);
    if (input_files.IsEmpty())
        return;
    load_shape_object_from_gallery(input_files);
}

void ObjectList::load_shape_object_from_gallery(const wxArrayString &input_files)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("add_gallery_files"))
        return;

    std::vector<boost::filesystem::path> paths;
    for (const auto &file : input_files)
        paths.push_back(into_path(file));

    assert(!paths.empty());
    wxString snapshot_label = (paths.size() == 1 ? _L("Add Shape from Gallery") : _L("Add Shapes from Gallery")) +
                              ": " + wxString::FromUTF8(paths.front().filename().string().c_str());
    for (size_t i = 1; i < paths.size(); ++i)
        snapshot_label += ", " + wxString::FromUTF8(paths[i].filename().string().c_str());

    Plater::CrashActionNote crash_note(crash::Action::AddPart);
    take_snapshot(snapshot_label);
    if (!wxGetApp().plater()->load_files(paths, true, false).empty())
        wxGetApp().mainframe->update_title();
}

void ObjectList::load_mesh_object(const TriangleMesh &mesh, const std::string &name, bool center)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("add_mesh"))
        return;

    PlaterAfterLoadAutoArrange plater_after_load_auto_arrange;
    // Add mesh to model as a new object
    Model &model = wxGetApp().plater()->model();

#ifdef _DEBUG
    check_model_ids_validity(model);
#endif /* _DEBUG */

    ModelObject *new_object = model.add_object();
    new_object->name = name;
    new_object->add_instance(); // each object should have at list one instance

    ModelVolume *new_volume = new_object->add_volume(mesh);
    new_object->sort_volumes(wxGetApp().app_config->get_bool("order_volumes"));
    new_volume->name = name;

    // set a default extruder value, since user can't add it manually
    new_volume->config.set_key_value("extruder", new ConfigOptionInt(0));
    new_object->invalidate_bounding_box();

    auto bb = mesh.bounding_box();
    new_object->translate(-bb.center());
    new_object->instances[0]->set_offset(center
                                             ? to_3d(wxGetApp().plater()->build_volume().bounding_volume2d().center(),
                                                     -new_object->origin_translation.z())
                                             : bb.center());

    new_object->ensure_on_bed();

    if (!s_multiple_beds.get_loading_project_flag())
        new_object->instances.front()->set_offset(
            new_object->instances.front()->get_offset() +
            s_multiple_beds.get_bed_translation(s_multiple_beds.get_active_bed()));

#ifdef _DEBUG
    check_model_ids_validity(model);
#endif /* _DEBUG */

    paste_objects_into_list({model.objects.size() - 1});

#ifdef _DEBUG
    check_model_ids_validity(model);
#endif /* _DEBUG */
}

bool ObjectList::del_object(const int obj_idx)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_object"))
        return false;

    return wxGetApp().plater()->delete_object_from_model(obj_idx);
}

// Delete subobject
bool ObjectList::del_subobject_item(wxDataViewItem &item)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_subobject_item"))
        return false;

    if (!item)
        return false;

    int obj_idx, idx;
    ItemType type;

    m_objects_model->GetItemInfo(item, type, obj_idx, idx);
    if (type == itUndef)
        return false;

    wxDataViewItem parent = m_objects_model->GetParent(item);

    InfoItemType item_info_type = m_objects_model->GetInfoItemType(item);
    if (type & itInstanceRoot && obj_idx != -1)
        del_instances_from_object(obj_idx);
    else if (type & itLayerRoot && obj_idx != -1)
        del_layers_from_object(obj_idx);
    else if (type & itLayer && obj_idx != -1)
        del_layer_from_object(obj_idx, m_objects_model->GetLayerRangeByItem(item));
    else if (type & itInfo && obj_idx != -1)
        del_info_item(obj_idx, item_info_type);
    else if (idx == -1 || !del_subobject_from_object(obj_idx, idx, type))
        return false;

    // If last volume item with warning was deleted, unmark object item
    if (type & itVolume)
    {
        const std::string &icon_name = get_warning_icon_name(ModelProcessing::get_object_mesh_stats(object(obj_idx)));
        m_objects_model->UpdateWarningIcon(parent, icon_name);
    }

    if (!(type & itInfo) || item_info_type != InfoItemType::CutConnectors)
    {
        // Connectors Item is already updated/deleted inside the del_info_item()
        m_objects_model->Delete(item);
        update_info_items(obj_idx);
    }

    return true;
}

void ObjectList::del_info_item(const int obj_idx, InfoItemType type)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_info_item"))
        return;

    Plater *plater = wxGetApp().plater();
    GLCanvas3D *cnv = plater->canvas3D();

    switch (type)
    {
    case InfoItemType::CustomSupports:
        cnv->get_gizmos_manager().reset_all_states();
        Plater::TakeSnapshot(plater, _L("Remove paint-on supports"));
        for (ModelVolume *mv : (*m_objects)[obj_idx]->volumes)
            mv->supported_facets.reset();
        break;

    case InfoItemType::CustomSeam:
        cnv->get_gizmos_manager().reset_all_states();
        Plater::TakeSnapshot(plater, _L("Remove paint-on seam"));
        for (ModelVolume *mv : (*m_objects)[obj_idx]->volumes)
            mv->seam_facets.reset();
        break;

    case InfoItemType::CutConnectors:
        if (!del_from_cut_object(true))
        {
            // there is no need to post EVT_GLCANVAS_SCHEDULE_BACKGROUND_PROCESS if nothing was changed
            return;
        }
        break;

    case InfoItemType::ColorMixing:
        cnv->get_gizmos_manager().reset_all_states();
        Plater::TakeSnapshot(plater, _L("Remove color mixing painting"));
        for (ModelVolume *mv : (*m_objects)[obj_idx]->volumes)
        {
            // Clear both legacy MMU paint and the active color-mixing paint+recipes so the
            // badge disappears regardless of which painting era produced the data.
            mv->mm_segmentation_facets.reset();
            mv->color_mixing_facets.reset();
            mv->color_mixing_palette.clear();
        }
        break;

    case InfoItemType::FuzzySkin:
        cnv->get_gizmos_manager().reset_all_states();
        Plater::TakeSnapshot(plater, _L("Remove paint-on fuzzy skin"));
        for (ModelVolume *mv : (*m_objects)[obj_idx]->volumes)
            mv->fuzzy_skin_facets.reset();
        break;

    case InfoItemType::Sinking:
        Plater::TakeSnapshot(plater, _L("Shift objects to build plate"));
        (*m_objects)[obj_idx]->ensure_on_bed();
        cnv->reload_scene(true, true);
        break;

    case InfoItemType::VariableLayerHeight:
        Plater::TakeSnapshot(plater, _L("Remove variable layer height"));
        (*m_objects)[obj_idx]->layer_height_profile.clear();
        if (cnv->is_layers_editing_enabled())
            cnv->force_main_toolbar_left_action(cnv->get_main_toolbar_item_id("layersediting"));
        break;

    case InfoItemType::Undef:
        assert(false);
        break;
    }
    cnv->event_poster()->postEvent(CanvasEventType::ScheduleBackgroundProcess);
}

void ObjectList::del_instances_from_object(const int obj_idx)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_instances"))
        return;

    auto &instances = (*m_objects)[obj_idx]->instances;
    if (instances.size() <= 1)
        return;

    take_snapshot(_(L("Delete All Instances from Object")));

    while (instances.size() > 1)
        instances.pop_back();

    (*m_objects)[obj_idx]->invalidate_bounding_box();

    changed_object(obj_idx);
}

void ObjectList::del_layer_from_object(const int obj_idx, const t_layer_height_range &layer_range)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_layer"))
        return;

    const auto del_range = object(obj_idx)->layer_config_ranges.find(layer_range);
    if (del_range == object(obj_idx)->layer_config_ranges.end())
        return;

    take_snapshot(_(L("Delete Height Range")));

    object(obj_idx)->layer_config_ranges.erase(del_range);

    changed_object(obj_idx);
}

void ObjectList::del_layers_from_object(const int obj_idx)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_layers"))
        return;

    object(obj_idx)->layer_config_ranges.clear();

    changed_object(obj_idx);
}

bool ObjectList::del_from_cut_object(bool is_cut_connector, bool is_model_part /* = false*/,
                                     bool is_negative_volume /* = false*/)
{
    // Refused while a calibration test is open, before the dialog
    if (wxGetApp().plater()->calibration_refuses("del_from_cut"))
        return false;

    const long buttons_style = is_cut_connector ? (wxYES | wxNO | wxCANCEL) : (wxYES | wxCANCEL);

    const wxString title = is_cut_connector     ? _L("Delete connector from object which is a part of cut")
                           : is_model_part      ? _L("Delete solid part from object which is a part of cut")
                           : is_negative_volume ? _L("Delete negative volume from object which is a part of cut")
                                                : "";

    const wxString msg_end =
        is_cut_connector
            ? ("\n" + _L("To save cut information you can delete all connectors from all related objects."))
            : "";

    InfoDialog dialog(
        wxGetApp().plater(), title,
        _L("This action will break a cut information.\n"
           "After that preFlight can't guarantee model consistency.") +
            "\n\n" +
            _L("To manipulate with solid parts or negative volumes you have to invalidate cut information first.") +
            msg_end,
        false, buttons_style | wxCANCEL_DEFAULT | wxICON_WARNING);

    dialog.SetButtonLabel(wxID_YES, _L("Invalidate cut info"));
    if (is_cut_connector)
        dialog.SetButtonLabel(wxID_NO, _L("Delete all connectors"));

    const int answer = dialog.ShowModal();
    if (answer == wxID_CANCEL)
        return false;

    if (answer == wxID_YES)
        invalidate_cut_info_for_selection();
    else if (answer == wxID_NO)
        delete_all_connectors_for_selection();
    return true;
}

bool ObjectList::del_subobject_from_object(const int obj_idx, const int idx, const int type)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_subobject"))
        return false;

    assert(idx >= 0);
    if (m_objects->empty() || int(m_objects->size()) <= obj_idx)
        // Cannot delete a wipe tower
        return false;

    ModelObject *object = (*m_objects)[obj_idx];

    if (type == itVolume)
    {
        const auto volume = object->volumes[idx];

        // if user is deleting the last solid part, throw error
        int solid_cnt = 0;
        for (auto vol : object->volumes)
            if (vol->is_model_part())
                ++solid_cnt;
        if (volume->is_model_part() && solid_cnt == 1)
        {
            DSKY::show_error(nullptr, _L("From Object List You can't delete the last solid part from object."));
            return false;
        }
        if (object->is_cut() && (volume->is_model_part() || volume->is_negative_volume()))
        {
            del_from_cut_object(volume->is_cut_connector(), volume->is_model_part(), volume->is_negative_volume());
            // in any case return false to break the deletion
            return false;
        }

        Plater::CrashActionNote crash_note(crash::Action::Delete);
        take_snapshot(_L("Delete Subobject"));

        object->delete_volume(idx);

        if (object->volumes.size() == 1)
        {
            wxDataViewItem obj_item = m_objects_model->GetItemById(obj_idx);
            const auto last_volume = object->volumes[0];
            if (!last_volume->config.empty())
            {
                object->config.apply(last_volume->config);
                last_volume->config.reset();

                // update extruder color in ObjectList
                if (obj_item)
                {
                    wxString extruder = object->config.has("extruder")
                                            ? wxString::Format("%d", object->config.extruder())
                                            : _L("default");
                    m_objects_model->SetExtruder(extruder, obj_item);
                }
                update_override_column(obj_item);
            }

            if (last_volume->is_text())
                m_objects_model->SetName(get_item_name(/*last_volume*/ object->name, true), obj_item);
        }
    }
    else if (type == itInstance)
    {
        if (object->instances.size() == 1)
        {
            DSKY::show_error(nullptr, _L("Last instance of an object cannot be deleted."));
            return false;
        }
        if (object->is_cut())
        {
            DSKY::show_error(nullptr, _L("Instance cannot be deleted from cut object."));
            return false;
        }

        Plater::CrashActionNote crash_note(crash::Action::Delete);
        take_snapshot(_L("Delete Instance"));
        object->delete_instance(idx);
    }
    else
        return false;

    changed_object(obj_idx);

    return true;
}

void ObjectList::split()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("list_split"))
        return;

    const auto item = GetSelection();
    const int obj_idx = get_selected_obj_idx();
    if (!item || obj_idx < 0)
        return;

    ModelVolume *volume;
    if (!get_volume_by_item(item, volume))
        return;
    DynamicPrintConfig &config = printer_config();
    const ConfigOption *nozzle_dmtrs_opt = config.option("nozzle_diameter", false);
    const auto nozzle_dmrs_cnt = (nozzle_dmtrs_opt == nullptr)
                                     ? size_t(1)
                                     : dynamic_cast<const ConfigOptionFloats *>(nozzle_dmtrs_opt)->values.size();
    if (!volume->is_splittable())
    {
        wxMessageBox(_(L("The selected object couldn't be split because it contains only one part.")));
        return;
    }

    Plater::CrashActionNote crash_note(crash::Action::Split);
    take_snapshot(_(L("Split to Parts")));

    ModelProcessing::split(volume, nozzle_dmrs_cnt);

    (*m_objects)[obj_idx]->input_file.clear();

    wxBusyCursor wait;

    add_volumes_to_object_in_list(obj_idx);

    changed_object(obj_idx);
    // update printable state for new volumes on canvas3D
    wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_object(obj_idx);

    // Update info items to reflect that custom supports were cleared (seams, fuzzy skin, MMU painting preserved).
    wxGetApp().obj_list()->update_info_items(obj_idx);
}

void ObjectList::merge(bool to_multipart_object)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("merge"))
        return;

    // merge selected objects to the multipart object
    if (to_multipart_object)
    {
        auto get_object_idxs = [this](std::vector<int> &obj_idxs, wxDataViewItemArray &sels)
        {
            // check selections and split instances to the separated objects...
            bool instance_selection = false;
            for (wxDataViewItem item : sels)
                if (m_objects_model->GetItemType(item) & itInstance)
                {
                    instance_selection = true;
                    break;
                }

            if (!instance_selection)
            {
                for (wxDataViewItem item : sels)
                {
                    assert(m_objects_model->GetItemType(item) & itObject);
                    obj_idxs.emplace_back(m_objects_model->GetIdByItem(item));
                }
                return;
            }

            // map of obj_idx -> set of selected instance_idxs
            std::map<int, std::set<int>> sel_map;
            std::set<int> empty_set;
            for (wxDataViewItem item : sels)
            {
                if (m_objects_model->GetItemType(item) & itObject)
                {
                    int obj_idx = m_objects_model->GetIdByItem(item);
                    int inst_cnt = (*m_objects)[obj_idx]->instances.size();
                    if (inst_cnt == 1)
                        sel_map.emplace(obj_idx, empty_set);
                    else
                        for (int i = 0; i < inst_cnt; i++)
                            sel_map[obj_idx].emplace(i);
                    continue;
                }
                int obj_idx = m_objects_model->GetIdByItem(m_objects_model->GetTopParent(item));
                sel_map[obj_idx].emplace(m_objects_model->GetInstanceIdByItem(item));
            }

            // all objects, created from the instances will be added to the end of list
            int new_objects_cnt = 0; // count of this new objects

            for (auto map_item : sel_map)
            {
                int obj_idx = map_item.first;
                // object with just 1 instance
                if (map_item.second.empty())
                {
                    obj_idxs.emplace_back(obj_idx);
                    continue;
                }

                // object with selected all instances
                if ((*m_objects)[map_item.first]->instances.size() == map_item.second.size())
                {
                    instances_to_separated_objects(obj_idx);
                    // first instance stay on its own place and another all add to the end of list :
                    obj_idxs.emplace_back(obj_idx);
                    new_objects_cnt += map_item.second.size() - 1;
                    continue;
                }

                // object with selected some of instances
                instances_to_separated_object(obj_idx, map_item.second);

                if (map_item.second.size() == 1)
                    new_objects_cnt += 1;
                else
                { // we should split to separate instances last object
                    instances_to_separated_objects(m_objects->size() - 1);
                    // all instances will stay at the end of list :
                    new_objects_cnt += map_item.second.size();
                }
            }

            // all instatnces are extracted to the separate objects and should be selected
            m_prevent_list_events = true;
            sels.Clear();
            for (int obj_idx : obj_idxs)
                sels.Add(m_objects_model->GetItemById(obj_idx));
            int obj_cnt = m_objects->size();
            for (int obj_idx = obj_cnt - new_objects_cnt; obj_idx < obj_cnt; obj_idx++)
            {
                sels.Add(m_objects_model->GetItemById(obj_idx));
                obj_idxs.emplace_back(obj_idx);
            }
            UnselectAll();
            SetSelections(sels);
            assert(!sels.IsEmpty());
            m_prevent_list_events = false;
        };

        std::vector<int> obj_idxs;
        wxDataViewItemArray sels;
        GetSelections(sels);
        assert(!sels.IsEmpty());

        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _L("Merge"));

        get_object_idxs(obj_idxs, sels);

        // resulted objects merge to the one
        Model *model = (*m_objects)[0]->get_model();
        ModelObject *new_object = model->add_object();
        new_object->name = _u8L("Merged");
        ModelConfig &config = new_object->config;

        for (int obj_idx : obj_idxs)
        {
            ModelObject *object = (*m_objects)[obj_idx];

            if (object->id() == (*m_objects)[obj_idxs.front()]->id())
            {
                new_object->add_instance();
                new_object->instances[0]->printable = false;
            }
            new_object->instances[0]->printable |= object->instances[0]->printable;

            const Transform3d new_inst_trafo = new_object->instances[0]->get_matrix().inverse() *
                                               object->instances[0]->get_matrix();

            // merge volumes
            for (const ModelVolume *volume : object->volumes)
            {
                ModelVolume *new_volume = new_object->add_volume(*volume);
                new_volume->set_transformation(new_inst_trafo * new_volume->get_matrix());
            }
            new_object->sort_volumes(wxGetApp().app_config->get_bool("order_volumes"));

            // merge settings
            auto new_opt_keys = config.keys();
            const ModelConfig &from_config = object->config;
            auto opt_keys = from_config.keys();

            for (auto &opt_key : opt_keys)
            {
                if (find(new_opt_keys.begin(), new_opt_keys.end(), opt_key) == new_opt_keys.end())
                {
                    const ConfigOption *option = from_config.option(opt_key);
                    if (!option)
                    {
                        // if current option doesn't exist in prints.get_edited_preset(),
                        // get it from default config values
                        option = DynamicPrintConfig::new_from_defaults_keys({opt_key})->option(opt_key);
                    }
                    config.set_key_value(opt_key, option->clone());
                }
            }
            // save extruder value if it was set
            if (object->volumes.size() == 1 && find(opt_keys.begin(), opt_keys.end(), "extruder") != opt_keys.end())
            {
                ModelVolume *volume = new_object->volumes.back();
                const ConfigOption *option = from_config.option("extruder");
                if (option)
                    volume->config.set_key_value("extruder", option->clone());
            }

            // merge layers
            for (const auto &range : object->layer_config_ranges)
                new_object->layer_config_ranges.emplace(range);
        }

        new_object->center_around_origin();
        new_object->translate_instances(-new_object->origin_translation);
        new_object->origin_translation = Vec3d::Zero();

        // remove selected objects
        remove();

        // Add new object(merged) to the object_list
        add_object_to_list(m_objects->size() - 1);
        select_item(m_objects_model->GetItemById(m_objects->size() - 1));
        update_selections_on_canvas();

        // update printable state for new volumes on canvas3D
        wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_object(int(model->objects.size()) - 1);
    }
    // merge all parts to the one single object
    // all part's settings will be lost
    else
    {
        wxDataViewItem item = GetSelection();
        if (!item)
            return;
        const int obj_idx = m_objects_model->GetIdByItem(item);
        if (obj_idx == -1)
            return;

        Plater::TakeSnapshot snapshot(wxGetApp().plater(), _L("Merge all parts to the one single object"));

        ModelObject *model_object = (*m_objects)[obj_idx];
        ModelProcessing::merge(model_object);

        m_objects_model->DeleteVolumeChildren(item);

        changed_object(obj_idx);
    }
}

void ObjectList::layers_editing()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("list_layers_editing"))
        return;

    const Selection &selection = scene_selection();
    const int obj_idx = selection.get_object_idx();
    wxDataViewItem item = obj_idx >= 0 && GetSelectedItemsCount() > 1 && selection.is_single_full_object()
                              ? m_objects_model->GetItemById(obj_idx)
                              : GetSelection();

    if (!item)
        return;

    const wxDataViewItem obj_item = m_objects_model->GetTopParent(item);
    wxDataViewItem layers_item = m_objects_model->GetLayerRootItem(obj_item);

    // if it doesn't exist now
    if (!layers_item.IsOk())
    {
        t_layer_config_ranges &ranges = object(obj_idx)->layer_config_ranges;

        // set some default value
        if (ranges.empty())
        {
            take_snapshot(_(L("Add Layers")));
            ranges[{0.0f, 2.0f}].assign_config(get_default_layer_config(obj_idx));
        }

        // create layer root item
        layers_item = add_layer_root_item(obj_item);
    }
    if (!layers_item.IsOk())
        return;

    // to correct visual hints for layers editing on the Scene, reset previous selection
    wxGetApp().obj_layers()->reset_selection();
    wxGetApp().plater()->canvas3D()->handle_sidebar_focus_event("", false);

    // select LayerRoor item and expand
    select_item(layers_item);
    Expand(layers_item);
}

wxDataViewItem ObjectList::add_layer_root_item(const wxDataViewItem obj_item)
{
    const int obj_idx = m_objects_model->GetIdByItem(obj_item);
    if (obj_idx < 0 || object(obj_idx)->layer_config_ranges.empty())
        return wxDataViewItem(nullptr);

    // create LayerRoot item
    wxDataViewItem layers_item = m_objects_model->AddLayersRoot(obj_item);

    // and create Layer item(s) according to the layer_config_ranges
    for (const auto &range : object(obj_idx)->layer_config_ranges)
        add_layer_item(range.first, layers_item);

    Expand(layers_item);
    return layers_item;
}

DynamicPrintConfig ObjectList::get_default_layer_config(const int obj_idx)
{
    DynamicPrintConfig config;
    coordf_t layer_height = object(obj_idx)->config.has("layer_height")
                                ? object(obj_idx)->config.opt_float("layer_height")
                                : wxGetApp().preset_bundle->prints.get_edited_preset().config.opt_float("layer_height");
    config.set_key_value("layer_height", new ConfigOptionFloat(layer_height));
    config.set_key_value("extruder", new ConfigOptionInt(0));

    return config;
}

bool ObjectList::get_volume_by_item(const wxDataViewItem &item, ModelVolume *&volume)
{
    auto obj_idx = get_selected_obj_idx();
    if (!item || obj_idx < 0)
        return false;
    const auto volume_id = m_objects_model->GetVolumeIdByItem(item);
    const bool split_part = m_objects_model->GetItemType(item) == itVolume;

    // object is selected
    if (volume_id < 0)
    {
        if (split_part || (*m_objects)[obj_idx]->volumes.size() > 1)
            return false;
        volume = (*m_objects)[obj_idx]->volumes[0];
    }
    // volume is selected
    else
        volume = (*m_objects)[obj_idx]->volumes[volume_id];

    return true;
}

bool ObjectList::is_splittable(bool to_objects)
{
    const wxDataViewItem item = GetSelection();
    if (!item)
        return false;

    if (to_objects)
    {
        ItemType type = m_objects_model->GetItemType(item);
        if (type == itVolume)
            return false;
        if (type == itObject || m_objects_model->GetItemType(m_objects_model->GetParent(item)) == itObject)
        {
            auto obj_idx = get_selected_obj_idx();
            if (obj_idx < 0)
                return false;
            const ModelObject *object = (*m_objects)[obj_idx];
            if (object->is_cut())
                return false;
            if (object->volumes.size() > 1)
                return true;
            return object->volumes[0]->is_splittable();
        }
        return false;
    }

    if (wxGetApp().get_mode() == comSimple)
        return false; // suppress to split to parts for simple mode

    ModelVolume *volume;
    if (!get_volume_by_item(item, volume) || !volume)
        return false;

    return volume->is_splittable();
}

bool ObjectList::selected_instances_of_same_object()
{
    wxDataViewItemArray sels;
    GetSelections(sels);

    const int obj_idx = m_objects_model->GetObjectIdByItem(sels.front());

    for (auto item : sels)
    {
        if (!(m_objects_model->GetItemType(item) & itInstance) || obj_idx != m_objects_model->GetObjectIdByItem(item))
            return false;
    }
    return true;
}

bool ObjectList::can_split_instances()
{
    const Selection &selection = scene_selection();
    return selection.is_multiple_full_instance() || selection.is_single_full_instance();
}

bool ObjectList::has_selected_cut_object() const
{
    wxDataViewItemArray sels;
    GetSelections(sels);
    if (sels.IsEmpty())
        return false;

    for (wxDataViewItem item : sels)
    {
        const int obj_idx = m_objects_model->GetObjectIdByItem(item);
        // A deleted item can still be in sels, so obj_idx is range checked.
        if (obj_idx >= 0 && obj_idx < int(m_objects->size()) && object(obj_idx)->is_cut())
            return true;
    }

    return false;
}

void ObjectList::invalidate_cut_info_for_selection()
{
    const wxDataViewItem item = GetSelection();
    if (item)
    {
        const int obj_idx = m_objects_model->GetObjectIdByItem(item);
        if (obj_idx >= 0)
            invalidate_cut_info_for_object(size_t(obj_idx));
    }
}

void ObjectList::invalidate_cut_info_for_object(int obj_idx)
{
    ModelObject *init_obj = object(obj_idx);
    if (!init_obj->is_cut())
        return;

    take_snapshot(_L("Invalidate cut info"));

    const CutId cut_id = init_obj->cut_id;
    // invalidate cut for related objects (which have the same cut_id)
    for (size_t idx = 0; idx < m_objects->size(); idx++)
        if (ModelObject *obj = object(int(idx)); obj->cut_id.is_equal(cut_id))
        {
            obj->invalidate_cut();
            update_info_items(idx);
            add_volumes_to_object_in_list(idx);
        }

    update_lock_icons_for_model();
}

void ObjectList::delete_all_connectors_for_selection()
{
    const wxDataViewItem item = GetSelection();
    if (item)
    {
        const int obj_idx = m_objects_model->GetObjectIdByItem(item);
        if (obj_idx >= 0)
            delete_all_connectors_for_object(size_t(obj_idx));
    }
}

void ObjectList::delete_all_connectors_for_object(int obj_idx)
{
    ModelObject *init_obj = object(obj_idx);
    if (!init_obj->is_cut())
        return;

    take_snapshot(_L("Delete all connectors"));

    const CutId cut_id = init_obj->cut_id;
    // Delete all connectors for related objects (which have the same cut_id)
    Model &model = wxGetApp().plater()->model();
    for (int idx = int(m_objects->size()) - 1; idx >= 0; idx--)
        if (ModelObject *obj = object(idx); obj->cut_id.is_equal(cut_id))
        {
            obj->delete_connectors();

            if (obj->volumes.empty() || !obj->has_solid_mesh())
            {
                model.delete_object(idx);
                m_objects_model->Delete(m_objects_model->GetItemById(idx));
                continue;
            }

            update_info_items(idx);
            add_volumes_to_object_in_list(idx);
            changed_object(int(idx));
        }

    update_lock_icons_for_model();
}

bool ObjectList::can_merge_to_multipart_object() const
{
    if (has_selected_cut_object())
        return false;

    wxDataViewItemArray sels;
    GetSelections(sels);
    if (sels.IsEmpty())
        return false;

    // should be selected just objects
    for (wxDataViewItem item : sels)
        if (!(m_objects_model->GetItemType(item) & (itObject | itInstance)))
            return false;

    return true;
}

bool ObjectList::can_merge_to_single_object() const
{
    int obj_idx = get_selected_obj_idx();
    if (obj_idx < 0)
        return false;

    // selected object should be multipart
    return (*m_objects)[obj_idx]->volumes.size() > 1;
}

wxPoint ObjectList::get_mouse_position_in_control() const
{
    return wxGetMousePosition() - this->GetScreenPosition();
}

// NO_PARAMETERS function call means that changed object index will be determine from Selection()
void ObjectList::changed_object(const int obj_idx /* = -1*/) const
{
    wxGetApp().plater()->changed_object(obj_idx < 0 ? get_selected_obj_idx() : obj_idx);
}

void ObjectList::part_selection_changed()
{
    if (m_extruder_editor)
        m_extruder_editor->Hide();
    int obj_idx = -1;
    int volume_id = -1;
    m_config = nullptr;
    wxString og_name = wxEmptyString;

    bool update_and_show_manipulations = false;
    bool update_and_show_settings = false;
    bool update_and_show_layers = false;

    bool enable_manipulation{true};
    bool disable_ss_manipulation{false};
    bool disable_ununiform_scale{false};

    ECoordinatesType coordinates_type = wxGetApp().obj_manipul()->get_coordinates_type();

    const auto item = GetSelection();

    GLGizmosManager &gizmos_mgr = wxGetApp().plater()->canvas3D()->get_gizmos_manager();

    if (item && m_objects_model->GetItemType(item) == itInfo &&
        m_objects_model->GetInfoItemType(item) == InfoItemType::CutConnectors)
    {
        og_name = _L("Connectors information");

        update_and_show_manipulations = true;
        enable_manipulation = false;
        disable_ununiform_scale = true;
    }
    else if (multiple_selection() || (item && m_objects_model->GetItemType(item) == itInstanceRoot))
    {
        const Selection &selection = scene_selection();

        if (selection.is_single_full_object())
        {
            og_name = _L("Object manipulation");
            coordinates_type = ECoordinatesType::World;
            update_and_show_manipulations = true;

            obj_idx = selection.get_object_idx();
            ModelObject *object = (*m_objects)[obj_idx];
            m_config = &object->config;
            disable_ss_manipulation = object->is_cut();
        }
        else
        {
            og_name = _L("Group manipulation");
            coordinates_type = ECoordinatesType::World;

            // don't show manipulation panel for case of all Object's parts selection
            update_and_show_manipulations = !selection.is_single_full_instance();

            if (int obj_idx = selection.get_object_idx(); obj_idx >= 0)
            {
                if (selection.is_any_volume() || selection.is_any_modifier())
                    enable_manipulation = !(*m_objects)[obj_idx]->is_cut();
                else // if (item && m_objects_model->GetItemType(item) == itInstanceRoot)
                    disable_ss_manipulation = (*m_objects)[obj_idx]->is_cut();
            }
            else
            {
                wxDataViewItemArray sels;
                GetSelections(sels);
                if (selection.is_single_full_object() || selection.is_multiple_full_instance())
                {
                    int obj_idx = m_objects_model->GetObjectIdByItem(sels.front());
                    disable_ss_manipulation = (*m_objects)[obj_idx]->is_cut();
                }
                else if (selection.is_mixed() || selection.is_multiple_full_object())
                {
                    std::map<CutId, std::set<int>> cut_objects;

                    // find cut objects
                    for (auto item : sels)
                    {
                        int obj_idx = m_objects_model->GetObjectIdByItem(item);
                        const ModelObject *obj = object(obj_idx);
                        if (obj->is_cut())
                        {
                            if (cut_objects.find(obj->cut_id) == cut_objects.end())
                                cut_objects[obj->cut_id] = std::set<int>{obj_idx};
                            else
                                cut_objects.at(obj->cut_id).insert(obj_idx);
                        }
                    }

                    // check if selected cut objects are "full selected"
                    for (auto cut_object : cut_objects)
                        if (cut_object.first.check_sum() != cut_object.second.size())
                        {
                            disable_ss_manipulation = true;
                            break;
                        }
                    disable_ununiform_scale = !cut_objects.empty();
                }
            }
        }
    }
    else
    {
        if (item)
        {
            const ItemType type = m_objects_model->GetItemType(item);
            const wxDataViewItem parent = m_objects_model->GetParent(item);
            obj_idx = m_objects_model->GetObjectIdByItem(item);
            ModelObject *object = (*m_objects)[obj_idx];

            if (parent == wxDataViewItem(nullptr) || type == itInfo)
            {
                og_name = _L("Object manipulation");
                m_config = &object->config;
                if (!scene_selection().is_single_full_instance() || coordinates_type > ECoordinatesType::Instance)
                    coordinates_type = ECoordinatesType::World;
                update_and_show_manipulations = true;

                if (type == itInfo)
                {
                    InfoItemType info_type = m_objects_model->GetInfoItemType(item);
                    switch (info_type)
                    {
                    case InfoItemType::VariableLayerHeight:
                    {
                        wxGetApp().plater()->toggle_layers_editing(true);
                        break;
                    }
                    case InfoItemType::CustomSupports:
                    case InfoItemType::CustomSeam:
                    case InfoItemType::ColorMixing:
                    case InfoItemType::FuzzySkin:
                    {
                        GLGizmosManager::EType gizmo_type = info_type == InfoItemType::CustomSupports
                                                                ? GLGizmosManager::EType::FdmSupports
                                                            : info_type == InfoItemType::CustomSeam
                                                                ? GLGizmosManager::EType::Seam
                                                            : info_type == InfoItemType::FuzzySkin
                                                                ? GLGizmosManager::EType::FuzzySkin
                                                                : GLGizmosManager::EType::ColorMixing;
                        if (gizmos_mgr.get_current_type() != gizmo_type)
                            gizmos_mgr.open_gizmo(gizmo_type);
                        break;
                    }
                    case InfoItemType::Sinking:
                    default:
                    {
                        break;
                    }
                    }
                }
                else
                    disable_ss_manipulation = object->is_cut();
            }
            else
            {
                if (type & itVolume)
                {
                    og_name = _L("Part manipulation");
                    volume_id = m_objects_model->GetVolumeIdByItem(item);
                    m_config = &object->volumes[volume_id]->config;
                    update_and_show_manipulations = true;
                    const ModelVolume *volume = object->volumes[volume_id];
                    enable_manipulation = !(object->is_cut() &&
                                            (volume->is_cut_connector() || volume->is_model_part()));
                }
                else if (type & itInstance)
                {
                    og_name = _L("Instance manipulation");
                    update_and_show_manipulations = true;

                    // fill m_config by object's values
                    m_config = &object->config;
                    disable_ss_manipulation = object->is_cut();
                }
                else if (type & (itLayerRoot | itLayer))
                {
                    og_name = type & itLayerRoot ? _L("Height ranges") : _L("Settings for height range");
                    update_and_show_layers = true;

                    if (type & itLayer)
                        m_config = &get_item_config(item);
                }
            }
        }
    }

    m_selected_object_id = obj_idx;

    // The override panel stays open while its item is the selection and closes when the item
    // leaves it. While it is open the manipulation and layer panels give it the room. A press on
    // the item's Overrides cell opens it with the selection itself, so the manipulation panel is
    // never shown in between the press and the release that would open it.
    ObjectSettings *overrides = wxGetApp().obj_settings();
    if (item && !multiple_selection() && m_override_press_item == item && !overrides->is_open_for(item))
        overrides->open_for(item);
    if (overrides->is_open())
    {
        if (item && !multiple_selection() && overrides->is_open_for(item))
            overrides->refresh();
        else
            overrides->close();
        update_and_show_settings = overrides->is_open();
    }
    if (update_and_show_settings)
    {
        update_and_show_manipulations = false;
        update_and_show_layers = false;
    }

    if (update_and_show_manipulations)
    {
        wxGetApp().obj_manipul()->get_og()->set_name(" " + og_name + " ");
        if (wxGetApp().obj_manipul()->get_coordinates_type() != coordinates_type)
            wxGetApp().obj_manipul()->set_coordinates_type(coordinates_type);

        if (item)
        {
            wxGetApp().obj_manipul()->update_item_name(m_objects_model->GetName(item));
            wxGetApp().obj_manipul()->update_warning_icon_state(get_mesh_errors_info(obj_idx, volume_id));
        }

        if (disable_ss_manipulation)
            wxGetApp().obj_manipul()->DisableScale();
        else
        {
            wxGetApp().obj_manipul()->Enable(enable_manipulation);
            if (disable_ununiform_scale)
                wxGetApp().obj_manipul()->DisableUnuniformScale();
        }

        if (GLGizmoScale3D *scale = dynamic_cast<GLGizmoScale3D *>(gizmos_mgr.get_gizmo(GLGizmosManager::Scale)))
            scale->enable_ununiversal_scale(!disable_ununiform_scale);
    }

    if (update_and_show_layers)
        wxGetApp().obj_layers()->get_og()->set_name(" " + og_name + " ");

    update_min_height();

    auto &panel = wxGetApp().sidebar();
    RedrawLock no_redraw(&panel);

    std::string opt_key;
    if (m_selected_object_id >= 0)
    {
        const ManipulationEditor *const editor = wxGetApp().obj_manipul()->get_focused_editor();
        if (editor != nullptr)
            opt_key = editor->get_full_opt_name();
    }
    wxGetApp().plater()->canvas3D()->handle_sidebar_focus_event(opt_key, !opt_key.empty());
    wxGetApp().plater()->canvas3D()->enable_moving(enable_manipulation);
    wxGetApp().obj_manipul()->UpdateAndShow(update_and_show_manipulations);
    wxGetApp().obj_layers()->UpdateAndShow(update_and_show_layers);

    // Minimize ObjectList when the override panel is shown
    wxGetApp().sidebar().set_object_settings_mode(update_and_show_settings);

    panel.Layout();
}

// The override column reads the item's config when it draws; a change to that config redraws it
void ObjectList::update_override_column(const wxDataViewItem &item)
{
    if (!item.IsOk())
        return;
    wxDataViewItem target = item;
    if (m_objects_model->GetItemType(target) & itInstance)
        target = m_objects_model->GetTopParent(target);
    m_objects_model->ItemChanged(target);
}

void ObjectList::update_info_items(size_t obj_idx, wxDataViewItemArray *selections /* = nullptr*/,
                                   bool added_object /* = false*/)
{
    if (obj_idx >= m_objects->size())
        return;

    wxDataViewItemArray sels;
    if (!selections)
    {
        GetSelections(sels);
        for (wxDataViewItem item : sels)
            if (item.IsOk() && m_objects_model->GetItemType(item) == itVolume)
            {
                selections = &sels;
                break;
            }
    }

    const ModelObject *model_object = (*m_objects)[obj_idx];
    wxDataViewItem item_obj = m_objects_model->GetItemById(obj_idx);
    assert(item_obj.IsOk());

    for (InfoItemType type :
         {InfoItemType::CustomSupports, InfoItemType::CustomSeam, InfoItemType::CutConnectors,
          InfoItemType::ColorMixing, InfoItemType::FuzzySkin, InfoItemType::Sinking, InfoItemType::VariableLayerHeight})
    {
        wxDataViewItem item = m_objects_model->GetInfoItemByType(item_obj, type);
        bool shows = item.IsOk();
        bool should_show = false;

        switch (type)
        {
        case InfoItemType::CustomSupports:
        case InfoItemType::CustomSeam:
        case InfoItemType::ColorMixing:
        case InfoItemType::FuzzySkin:
            should_show = printer_technology() == ptFFF &&
                          std::any_of(model_object->volumes.begin(), model_object->volumes.end(),
                                      [type](const ModelVolume *mv)
                                      {
                                          // ColorMixing badge fires on either active color-mixing
                                          // paint OR legacy MMU paint -- so old 3MFs still surface
                                          // a badge the user can clear.
                                          return !(type == InfoItemType::CustomSupports ? mv->supported_facets.empty()
                                                   : type == InfoItemType::CustomSeam   ? mv->seam_facets.empty()
                                                   : type == InfoItemType::FuzzySkin
                                                       ? mv->fuzzy_skin_facets.empty()
                                                       : (mv->color_mixing_facets.empty() &&
                                                          mv->mm_segmentation_facets.empty()));
                                      });
            break;

        case InfoItemType::CutConnectors:
            should_show = model_object->is_cut() && model_object->has_connectors() && model_object->volumes.size() > 1;
            break;
        case InfoItemType::VariableLayerHeight:
            should_show = printer_technology() == ptFFF && !model_object->layer_height_profile.empty();
            break;
        case InfoItemType::Sinking:
        {
            should_show = printer_technology() == ptFFF && wxGetApp().plater()->canvas3D()->is_object_sinking(obj_idx);
            break;
        }
        default:
            break;
        }

        if (!shows && should_show)
        {
            m_objects_model->AddInfoChild(item_obj, type);
            Expand(item_obj);
            if (added_object)
                wxGetApp().notification_manager()->push_updated_item_info_notification(type);
        }
        else if (shows && !should_show)
        {
            if (!selections && IsSelected(item))
            {
                Unselect(item);
                Select(item_obj);
            }
            m_objects_model->Delete(item);
            if (selections && selections->Index(item) != wxNOT_FOUND)
            {
                // If info item was deleted from the list,
                // it's need to be deleted from selection array, if it was there
                selections->Remove(item);
                // Select item_obj, if info_item doesn't exist for item anymore, but was selected
                if (selections->Index(item_obj) == wxNOT_FOUND)
                    selections->Add(item_obj);
            }
        }
    }
}

static wxString extruder2str(int extruder)
{
    return extruder == 0 ? _L("default") : wxString::Format("%d", extruder);
}

static bool can_add_volumes_to_object(const ModelObject *object)
{
    bool can = object->volumes.size() > 1;

    if (can && object->is_cut())
    {
        int no_connectors_cnt = 0;
        for (const ModelVolume *v : object->volumes)
            if (!v->is_cut_connector())
            {
                if (!v->is_model_part())
                    return true;
                no_connectors_cnt++;
            }
        can = no_connectors_cnt > 1;
    }

    return can;
}

wxDataViewItemArray ObjectList::add_volumes_to_object_in_list(
    size_t obj_idx, std::function<bool(const ModelVolume *)> add_to_selection /* = nullptr*/)
{
    const bool is_prevent_list_events = m_prevent_list_events;
    m_prevent_list_events = true;

    wxDataViewItem object_item = m_objects_model->GetItemById(int(obj_idx));
    m_objects_model->DeleteVolumeChildren(object_item);

    wxDataViewItemArray items;

    const ModelObject *object = (*m_objects)[obj_idx];
    // add volumes to the object
    if (can_add_volumes_to_object(object))
    {
        if (object->volumes.size() > 1)
        {
            wxString obj_item_name = from_u8(object->name);
            if (m_objects_model->GetName(object_item) != obj_item_name)
                m_objects_model->SetName(obj_item_name, object_item);
        }

        int volume_idx{-1};
        for (const ModelVolume *volume : object->volumes)
        {
            ++volume_idx;
            if (object->is_cut() && volume->is_cut_connector())
                continue;
            const wxDataViewItem &vol_item = m_objects_model->AddVolumeChild(
                object_item, get_item_name(volume->name, volume->is_text()), volume_idx, volume->type(),
                volume->is_text(), volume->is_svg(), get_warning_icon_name(volume->mesh().stats()),
                extruder2str(volume->config.has("extruder") ? volume->config.extruder() : 0));

            if (add_to_selection && add_to_selection(volume))
                items.Add(vol_item);
        }
        Expand(object_item);
    }

    m_prevent_list_events = is_prevent_list_events;
    return items;
}

void ObjectList::add_object_to_list(size_t obj_idx, bool call_selection_changed)
{
    auto model_object = (*m_objects)[obj_idx];
    const wxString &item_name = get_item_name(model_object->name, model_object->is_text());
    const auto item = m_objects_model->AddObject(
        item_name, extruder2str(model_object->config.has("extruder") ? model_object->config.extruder() : 0),
        get_warning_icon_name(model_object->mesh().stats()), model_object->is_cut());

    update_info_items(obj_idx, nullptr, call_selection_changed);

    add_volumes_to_object_in_list(obj_idx);

    // add instances to the object, if it has those
    if (model_object->instances.size() > 1)
    {
        std::vector<bool> print_idicator(model_object->instances.size());
        for (size_t i = 0; i < model_object->instances.size(); ++i)
            print_idicator[i] = model_object->instances[i]->printable;

        const wxDataViewItem object_item = m_objects_model->GetItemById(obj_idx);
        m_objects_model->AddInstanceChild(object_item, print_idicator);
        Expand(m_objects_model->GetInstanceRootItem(object_item));
    }
    else
        m_objects_model->SetPrintableState(model_object->instances[0]->printable ? piPrintable : piUnprintable,
                                           obj_idx);

    // Add layers if it has
    add_layer_root_item(item);

#ifndef __WXOSX__
    if (call_selection_changed)
        selection_changed();
#endif //__WXMSW__
}

void ObjectList::delete_object_from_list()
{
    auto item = GetSelection();
    if (!item)
        return;
    if (m_objects_model->GetParent(item) == wxDataViewItem(nullptr))
        select_item([this, item]() { return m_objects_model->Delete(item); });
    else
        select_item([this, item]() { return m_objects_model->Delete(m_objects_model->GetParent(item)); });
}

void ObjectList::delete_object_from_list(const size_t obj_idx)
{
    select_item([this, obj_idx]() { return m_objects_model->Delete(m_objects_model->GetItemById(obj_idx)); });
}

void ObjectList::delete_volume_from_list(const size_t obj_idx, const size_t vol_idx)
{
    select_item([this, obj_idx, vol_idx]()
                { return m_objects_model->Delete(m_objects_model->GetItemByVolumeId(obj_idx, vol_idx)); });
}

void ObjectList::delete_instance_from_list(const size_t obj_idx, const size_t inst_idx)
{
    select_item([this, obj_idx, inst_idx]()
                { return m_objects_model->Delete(m_objects_model->GetItemByInstanceId(obj_idx, inst_idx)); });
}

void ObjectList::update_lock_icons_for_model()
{
    for (size_t obj_idx = 0; obj_idx < (*m_objects).size(); ++obj_idx)
        if (!(*m_objects)[obj_idx]->is_cut())
            m_objects_model->UpdateLockIcon(m_objects_model->GetItemById(int(obj_idx)), false);
}

bool ObjectList::delete_from_model_and_list(const ItemType type, const int obj_idx, const int sub_obj_idx)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("delete_item"))
        return false;

    if (type & (itObject | itVolume | itInstance))
    {
        if (type & itObject)
        {
            bool was_cut = object(obj_idx)->is_cut();
            if (del_object(obj_idx))
            {
                delete_object_from_list(obj_idx);
                if (was_cut)
                    update_lock_icons_for_model();
                return true;
            }
            return false;
        }
        if (del_subobject_from_object(obj_idx, sub_obj_idx, type))
        {
            type == itVolume ? delete_volume_from_list(obj_idx, sub_obj_idx)
                             : delete_instance_from_list(obj_idx, sub_obj_idx);
            return true;
        }
    }
    return false;
}

bool ObjectList::delete_from_model_and_list(const std::vector<ItemForDelete> &items_for_delete)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("delete_items"))
        return false;

    if (items_for_delete.empty())
        return false;

    m_prevent_list_events = true;
    ScopeGuard sg_prevent_list_events = ScopeGuard([this]() { m_prevent_list_events = false; });

    std::set<size_t> modified_objects_ids;
    for (std::vector<ItemForDelete>::const_reverse_iterator item = items_for_delete.rbegin();
         item != items_for_delete.rend(); ++item)
    {
        if (!(item->type & (itObject | itVolume | itInstance)))
            continue;
        if (item->type & itObject)
        {
            bool was_cut = object(item->obj_idx)->is_cut();
            if (!del_object(item->obj_idx))
                return false; // continue;
            m_objects_model->Delete(m_objects_model->GetItemById(item->obj_idx));
            if (was_cut)
                update_lock_icons_for_model();
        }
        else
        {
            if (!del_subobject_from_object(item->obj_idx, item->sub_obj_idx, item->type))
                return false; // continue;
            if (item->type & itVolume)
            {
                m_objects_model->Delete(m_objects_model->GetItemByVolumeId(item->obj_idx, item->sub_obj_idx));
                ModelObject *obj = object(item->obj_idx);
                if (obj->volumes.size() == 1)
                {
                    wxDataViewItem parent = m_objects_model->GetItemById(item->obj_idx);
                    if (obj->config.has("extruder"))
                    {
                        const wxString extruder = wxString::Format("%d", obj->config.extruder());
                        m_objects_model->SetExtruder(extruder, parent);
                    }
                    // If last volume item with warning was deleted, unmark object item
                    m_objects_model->UpdateWarningIcon(parent, get_warning_icon_name(
                                                                   ModelProcessing::get_object_mesh_stats(obj)));
                }
                wxGetApp().plater()->canvas3D()->ensure_on_bed(item->obj_idx, true);
            }
            else
                m_objects_model->Delete(m_objects_model->GetItemByInstanceId(item->obj_idx, item->sub_obj_idx));
        }

        modified_objects_ids.insert(static_cast<size_t>(item->obj_idx));
    }

    for (size_t id : modified_objects_ids)
    {
        update_info_items(id);
    }

    m_prevent_list_events = false;
    if (modified_objects_ids.empty())
        return false;
    part_selection_changed();

    return true;
}

void ObjectList::delete_all_objects_from_list()
{
    m_prevent_list_events = true;
    this->UnselectAll();
    m_objects_model->DeleteAll();
    m_prevent_list_events = false;
    part_selection_changed();
}

void ObjectList::increase_object_instances(const size_t obj_idx, const size_t num)
{
    select_item([this, obj_idx, num]()
                { return m_objects_model->AddInstanceChild(m_objects_model->GetItemById(obj_idx), num); });
    selection_changed();
}

void ObjectList::decrease_object_instances(const size_t obj_idx, const size_t num)
{
    select_item([this, obj_idx, num]()
                { return m_objects_model->DeleteLastInstance(m_objects_model->GetItemById(obj_idx), num); });
}

void ObjectList::unselect_objects()
{
    if (!GetSelection())
        return;

    m_prevent_list_events = true;
    UnselectAll();
    part_selection_changed();
    m_prevent_list_events = false;
}

void ObjectList::select_object_item(bool is_msr_gizmo)
{
    if (wxDataViewItem item = GetSelection())
    {
        ItemType type = m_objects_model->GetItemType(item);
        if ((is_msr_gizmo && type == itVolume) || type == itObject)
            return;

        if (wxDataViewItem obj_item = m_objects_model->GetTopParent(item))
        {
            m_prevent_list_events = true;
            UnselectAll();
            Select(obj_item);
            part_selection_changed();
            m_prevent_list_events = false;
        }
    }
}

static void update_selection(wxDataViewItemArray &sels, ObjectList::SELECTION_MODE mode, ObjectDataViewModel *model)
{
    if (mode == ObjectList::smInstance)
    {
        for (auto &item : sels)
        {
            ItemType type = model->GetItemType(item);
            if (type == itObject)
                continue;
            if (type == itInstanceRoot)
            {
                wxDataViewItem obj_item = model->GetParent(item);
                sels.Remove(item);
                sels.Add(obj_item);
                update_selection(sels, mode, model);
                return;
            }
            if (type == itInstance)
            {
                wxDataViewItemArray instances;
                model->GetChildren(model->GetParent(item), instances);
                assert(instances.Count() > 0);
                size_t selected_instances_cnt = 0;
                for (auto &inst : instances)
                {
                    if (sels.Index(inst) == wxNOT_FOUND)
                        break;
                    selected_instances_cnt++;
                }

                if (selected_instances_cnt == instances.Count())
                {
                    wxDataViewItem obj_item = model->GetTopParent(item);
                    for (auto &inst : instances)
                        sels.Remove(inst);
                    sels.Add(obj_item);
                    update_selection(sels, mode, model);
                    return;
                }
            }
            else
                return;
        }
    }
}

void ObjectList::remove()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("list_remove"))
        return;

    if (GetSelectedItemsCount() == 0)
        return;

    auto delete_item = [this](wxDataViewItem item)
    {
        wxDataViewItem parent = m_objects_model->GetParent(item);
        ItemType type = m_objects_model->GetItemType(item);
        if (type & itObject)
        {
            if (!delete_from_model_and_list(itObject, m_objects_model->GetIdByItem(item), -1))
                return item;
        }
        else
        {
            if (type & (itLayer | itInstance))
            {
                // In case there is just one layer or two instances and we delete it, del_subobject_item will
                // also remove the parent item. Selection should therefore pass to the top parent (object).
                wxDataViewItemArray children;
                if (m_objects_model->GetChildren(parent, children) == (type & itLayer ? 1 : 2))
                    parent = m_objects_model->GetTopParent(item);
            }

            if (!del_subobject_item(item))
                return item;
        }

        return parent;
    };

    wxDataViewItemArray sels;
    GetSelections(sels);

    wxDataViewItem parent = wxDataViewItem(nullptr);

    if (sels.Count() == 1)
        parent = delete_item(GetSelection());
    else
    {
        SELECTION_MODE sels_mode = m_selection_mode;
        UnselectAll();
        update_selection(sels, sels_mode, m_objects_model);

        Plater::CrashActionNote crash_note(crash::Action::Delete);
        Plater::TakeSnapshot snapshot = Plater::TakeSnapshot(wxGetApp().plater(), _(L("Delete Selected")));

        for (auto &item : sels)
        {
            if (m_objects_model->InvalidItem(
                    item)) // item can be deleted for this moment (like last 2 Instances or Volumes)
                continue;
            parent = delete_item(item);
            if (parent == item && m_objects_model->GetItemType(item) & itObject) // Object wasn't deleted
                break;
        }
    }

    if (parent && !m_objects_model->InvalidItem(parent))
    {
        select_item(parent);
        update_selections_on_canvas();
    }
}

void ObjectList::del_layer_range(const t_layer_height_range &range)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("del_layer_range"))
        return;

    const int obj_idx = get_selected_obj_idx();
    if (obj_idx < 0)
        return;

    t_layer_config_ranges &ranges = object(obj_idx)->layer_config_ranges;

    wxDataViewItem selectable_item = GetSelection();

    if (ranges.size() == 1)
        selectable_item = m_objects_model->GetParent(selectable_item);

    wxDataViewItem layer_item = m_objects_model->GetItemByLayerRange(obj_idx, range);
    del_subobject_item(layer_item);

    select_item(selectable_item);
}

// The slicer's own minimum for the extruder (0 is the default extruder): a Min layer height of 0 reads as 0.07 mm,
// and no minimum is under 0.01 mm
static double get_min_layer_height(const int extruder_idx)
{
    const DynamicPrintConfig &config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    return Slicing::min_layer_height_from_nozzle(config, std::max(1, extruder_idx));
}

static double get_max_layer_height(const int extruder_idx)
{
    const DynamicPrintConfig &config = wxGetApp().preset_bundle->printers.get_edited_preset().config;
    int extruder_idx_zero_based = std::max(0, extruder_idx - 1);
    double max_layer_height = config.opt_float("max_layer_height", extruder_idx_zero_based);

    // In case max_layer_height is set to zero, it should default to 75 % of nozzle diameter:
    if (max_layer_height < EPSILON)
        max_layer_height = 0.75 * config.opt_float("nozzle_diameter", extruder_idx_zero_based);

    return max_layer_height;
}

// When editing this function, please synchronize the conditions with can_add_new_range_after_current().
void ObjectList::add_layer_range_after_current(const t_layer_height_range current_range)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("add_layer_range"))
        return;

    const int obj_idx = get_selected_obj_idx();
    assert(obj_idx >= 0);
    if (obj_idx < 0)
        // This should not happen.
        return;

    const wxDataViewItem layers_item = GetSelection();

    auto &ranges = object(obj_idx)->layer_config_ranges;
    auto it_range = ranges.find(current_range);
    assert(it_range != ranges.end());
    if (it_range == ranges.end())
        // This shoudl not happen.
        return;

    auto it_next_range = it_range;
    bool changed = false;
    if (++it_next_range == ranges.end())
    {
        // Adding a new layer height range after the last one.
        take_snapshot(_(L("Add Height Range")));
        changed = true;

        const t_layer_height_range new_range = {current_range.second, current_range.second + 2.};
        ranges[new_range].assign_config(get_default_layer_config(obj_idx));
        add_layer_item(new_range, layers_item);
    }
    else if (const std::pair<coordf_t, coordf_t> &next_range = it_next_range->first;
             current_range.second <= next_range.first)
    {
        const int layer_idx = m_objects_model->GetItemIdByLayerRange(obj_idx, next_range);
        assert(layer_idx >= 0);
        if (layer_idx >= 0)
        {
            if (current_range.second == next_range.first)
            {
                // Splitting the next layer height range to two.
                const auto old_config = ranges.at(next_range);
                const coordf_t delta = next_range.second - next_range.first;
                // Layer height of the current layer.
                const coordf_t old_min_layer_height = get_min_layer_height(old_config.extruder());
                // Layer height of the layer to be inserted.
                const coordf_t new_min_layer_height = get_min_layer_height(0);
                if (delta >= old_min_layer_height + new_min_layer_height - EPSILON)
                {
                    const coordf_t middle_layer_z = (new_min_layer_height > 0.5 * delta)
                                                        ? next_range.second - new_min_layer_height
                                                        : next_range.first +
                                                              std::max(old_min_layer_height, 0.5 * delta);
                    t_layer_height_range new_range = {middle_layer_z, next_range.second};

                    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _(L("Add Height Range")));
                    changed = true;

                    // create new 2 layers instead of deleted one
                    // delete old layer

                    wxDataViewItem layer_item = m_objects_model->GetItemByLayerRange(obj_idx, next_range);
                    del_subobject_item(layer_item);

                    ranges[new_range] = old_config;
                    add_layer_item(new_range, layers_item, layer_idx);

                    new_range = {current_range.second, middle_layer_z};
                    ranges[new_range].assign_config(get_default_layer_config(obj_idx));
                    add_layer_item(new_range, layers_item, layer_idx);
                }
            }
            else if (next_range.first - current_range.second >= get_min_layer_height(0) - EPSILON)
            {
                // Filling in a gap between the current and a new layer height range with a new one.
                take_snapshot(_(L("Add Height Range")));
                changed = true;

                const t_layer_height_range new_range = {current_range.second, next_range.first};
                ranges[new_range].assign_config(get_default_layer_config(obj_idx));
                add_layer_item(new_range, layers_item, layer_idx);
            }
        }
    }

    if (changed)
        changed_object(obj_idx);

    // The layer range panel is updated even if this function does not change the layer ranges, as the panel update
    // may have been postponed from the "kill focus" event of a text field, if the focus was lost for the "add layer" button.
    // select item to update layers sizer
    select_item(layers_item);
}

// Returning an empty string means that the layer could be added after the current layer.
// Otherwise an error tooltip is returned.
// When editing this function, please synchronize the conditions with add_layer_range_after_current().
wxString ObjectList::can_add_new_range_after_current(const t_layer_height_range current_range)
{
    const int obj_idx = get_selected_obj_idx();
    assert(obj_idx >= 0);
    if (obj_idx < 0)
        // This should not happen.
        return "ObjectList assert";

    auto &ranges = object(obj_idx)->layer_config_ranges;
    auto it_range = ranges.find(current_range);
    assert(it_range != ranges.end());
    if (it_range == ranges.end())
        // This shoudl not happen.
        return "ObjectList assert";

    auto it_next_range = it_range;
    if (++it_next_range == ranges.end())
        // Adding a layer after the last layer is always possible.
        return "";

    if (const std::pair<coordf_t, coordf_t> &next_range = it_next_range->first;
        current_range.second <= next_range.first)
    {
        if (current_range.second == next_range.first)
        {
            if (next_range.second - next_range.first <
                get_min_layer_height(it_next_range->second.extruder()) + get_min_layer_height(0) - EPSILON)
                return _(L("Cannot insert a new layer range after the current layer range.\n"
                           "The next layer range is too thin to be split to two\n"
                           "without violating the minimum layer height."));
        }
        else if (next_range.first - current_range.second < get_min_layer_height(0) - EPSILON)
        {
            return _(L("Cannot insert a new layer range between the current and the next layer range.\n"
                       "The gap between the current layer range and the next layer range\n"
                       "is thinner than the minimum layer height allowed."));
        }
    }
    else
        return _(L("Cannot insert a new layer range after the current layer range.\n"
                   "Current layer range overlaps with the next layer range."));

    // All right, new layer height range could be inserted.
    return "";
}

void ObjectList::add_layer_item(const t_layer_height_range &range, const wxDataViewItem layers_item,
                                const int layer_idx /* = -1*/)
{
    const int obj_idx = m_objects_model->GetObjectIdByItem(layers_item);
    if (obj_idx < 0)
        return;

    // Every range is listed; one without the extruder key shows the default extruder
    const ModelConfig &config = object(obj_idx)->layer_config_ranges[range];
    if (!config.has("extruder"))
        DBG_COUNT_LOAD("LAYER_RANGE_EXTRUDER_KEY_MISSING");

    m_objects_model->AddLayersChild(layers_item, range, extruder2str(config.extruder()), layer_idx);
}

double ObjectList::layer_range_height(const ModelObject &object, const t_layer_height_range &range)
{
    const auto it_range = object.layer_config_ranges.find(range);
    if (it_range != object.layer_config_ranges.end() && it_range->second.has("layer_height"))
    {
        const double height = it_range->second.opt_float("layer_height");
        if (layer_height_usable(height))
            return height;
        // The slicer prints a height it cannot step by at the object's layer height, so the list shows that height
        DBG_COUNT_LOAD("LAYER_RANGE_HEIGHT_UNUSABLE_SHOWN");
    }
    else
        DBG_COUNT_LOAD("LAYER_RANGE_HEIGHT_KEY_MISSING");

    // The height get_default_layer_config gives a new range: the object's own, else the edited print preset's
    return object.config.has("layer_height")
               ? object.config.opt_float("layer_height")
               : wxGetApp().preset_bundle->prints.get_edited_preset().config.opt_float("layer_height");
}

bool ObjectList::edit_layer_range(const t_layer_height_range &range, coordf_t layer_height)
{
    // Refused while a calibration test is open, before the range is looked up and so made
    if (wxGetApp().plater()->calibration_refuses("edit_layer_height"))
        return false;

    // Use m_selected_object_id instead of get_selected_obj_idx()
    // because of get_selected_obj_idx() return obj_idx for currently selected item.
    // But edit_layer_range(...) function can be called, when Selection in ObjectList could be changed
    const int obj_idx = m_selected_object_id;
    if (obj_idx < 0)
        return false;

    ModelConfig *config = &object(obj_idx)->layer_config_ranges[range];
    if (fabs(layer_height - layer_range_height(*object(obj_idx), range)) < EPSILON)
        return false;

    const int extruder_idx = config->extruder();

    if (layer_height >= get_min_layer_height(extruder_idx) && layer_height <= get_max_layer_height(extruder_idx))
    {
        config->set_key_value("layer_height", new ConfigOptionFloat(layer_height));
        changed_object(obj_idx);
        return true;
    }

    return false;
}

bool ObjectList::edit_layer_range(const t_layer_height_range &range, const t_layer_height_range &new_range,
                                  bool dont_update_ui)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("edit_layer_range"))
        return false;

    // Use m_selected_object_id instead of get_selected_obj_idx()
    // because of get_selected_obj_idx() return obj_idx for currently selected item.
    // But edit_layer_range(...) function can be called, when Selection in ObjectList could be changed
    const int obj_idx = m_selected_object_id;
    if (obj_idx < 0)
        return false;

    take_snapshot(_L("Edit Height Range"));

    const ItemType sel_type = m_objects_model->GetItemType(GetSelection());

    auto &ranges = object(obj_idx)->layer_config_ranges;

    {
        ModelConfig config = std::move(ranges[range]);
        ranges.erase(range);
        ranges[new_range] = std::move(config);
    }

    changed_object(obj_idx);

    wxDataViewItem root_item = m_objects_model->GetLayerRootItem(m_objects_model->GetItemById(obj_idx));
    // To avoid update selection after deleting of a selected item (under GTK)
    // set m_prevent_list_events to true
    m_prevent_list_events = true;
    m_objects_model->DeleteChildren(root_item);

    if (root_item.IsOk())
    {
        // create Layer item(s) according to the layer_config_ranges
        for (const auto &r : ranges)
            add_layer_item(r.first, root_item);
    }

    // if this function was invoked from wxEVT_CHANGE_SELECTION selected item could be other than itLayer or itLayerRoot
    if (!dont_update_ui && (sel_type & (itLayer | itLayerRoot)))
        select_item(sel_type & itLayer ? m_objects_model->GetItemByLayerRange(obj_idx, new_range) : root_item);

    Expand(root_item);

    m_prevent_list_events = false;
    return true;
}

void ObjectList::init_objects()
{
    m_objects = &wxGetApp().model().objects;
}

bool ObjectList::multiple_selection() const
{
    return GetSelectedItemsCount() > 1;
}

bool ObjectList::is_selected(const ItemType type) const
{
    const wxDataViewItem &item = GetSelection();
    if (item)
        return m_objects_model->GetItemType(item) == type;

    return false;
}

bool ObjectList::is_connectors_item_selected() const
{
    const wxDataViewItem &item = GetSelection();
    if (item)
        return m_objects_model->GetItemType(item) == itInfo &&
               m_objects_model->GetInfoItemType(item) == InfoItemType::CutConnectors;

    return false;
}

bool ObjectList::is_connectors_item_selected(const wxDataViewItemArray &sels) const
{
    for (auto item : sels)
        if (m_objects_model->GetItemType(item) == itInfo &&
            m_objects_model->GetInfoItemType(item) == InfoItemType::CutConnectors)
            return true;

    return false;
}

int ObjectList::get_selected_layers_range_idx() const
{
    const wxDataViewItem &item = GetSelection();
    if (!item)
        return -1;

    const ItemType type = m_objects_model->GetItemType(item);
    return type & itLayer ? m_objects_model->GetLayerIdByItem(item) : -1;
}

void ObjectList::update_selections()
{
    const Selection &selection = scene_selection();
    wxDataViewItemArray sels;

    if ((m_selection_mode & (smLayer | smLayerRoot)) == 0)
        m_selection_mode = smInstance;

    // We doesn't update selection if itLayerRoot | itLayer Item for the current object/part is selected
    if (GetSelectedItemsCount() == 1 && m_objects_model->GetItemType(GetSelection()) & (itLayerRoot | itLayer))
    {
        const auto item = GetSelection();
        if (selection.is_single_full_object())
        {
            if (m_objects_model->GetItemType(m_objects_model->GetParent(item)) & (itObject | itLayerRoot | itLayer) &&
                m_objects_model->GetObjectIdByItem(item) == selection.get_object_idx())
                return;
            sels.Add(m_objects_model->GetItemById(selection.get_object_idx()));
        }
        else if (selection.is_single_volume_or_modifier())
        {
            const auto gl_vol = selection.get_first_volume();
            if (m_objects_model->GetVolumeIdByItem(m_objects_model->GetParent(item)) == gl_vol->volume_idx())
                return;
        }
        // but if there is selected only one of several instances by context menu,
        // then select this instance in ObjectList
        else if (selection.is_single_full_instance())
            sels.Add(m_objects_model->GetItemByInstanceId(selection.get_object_idx(), selection.get_instance_idx()));
        // Can be the case, when we have selected itLayerRoot | itLayer in the ObjectList and selected object/instance in the Scene
        // and then select some object/instance in 3DScene using Ctrt+left click
        // Fix for object list update issue
        else
        {
            // Unselect all items in ObjectList
            m_last_selected_item = wxDataViewItem(nullptr);
            m_prevent_list_events = true;
            UnselectAll();
            m_prevent_list_events = false;
            // call this function again to update selection from the canvas
            update_selections();
            return;
        }
    }
    else if (selection.is_single_full_object() || selection.is_multiple_full_object())
    {
        const Selection::ObjectIdxsToInstanceIdxsMap &objects_content = selection.get_content();
        // it's impossible to select Layer or LayerRoot for several objects
        if (!selection.is_multiple_full_object() && (m_selection_mode & (smLayer | smLayerRoot)))
        {
            auto obj_idx = objects_content.begin()->first;
            wxDataViewItem obj_item = m_objects_model->GetItemById(obj_idx);
            if (m_selection_mode & smLayerRoot)
                sels.Add(m_objects_model->GetLayerRootItem(obj_item));
            else if (m_selection_mode & smLayer)
            {
                if (m_selected_layers_range_idx >= 0)
                    sels.Add(m_objects_model->GetItemByLayerId(obj_idx, m_selected_layers_range_idx));
                else
                    sels.Add(obj_item);
            }
        }
        else
        {
            for (const auto &object : objects_content)
            {
                if (object.second.size() == 1) // object with 1 instance
                    sels.Add(m_objects_model->GetItemById(object.first));
                else if (object.second.size() > 1) // object with several instances
                {
                    wxDataViewItemArray current_sels;
                    GetSelections(current_sels);
                    const wxDataViewItem frst_inst_item = m_objects_model->GetItemByInstanceId(object.first, 0);

                    bool root_is_selected = false;
                    for (const auto &item : current_sels)
                        if (item == m_objects_model->GetParent(frst_inst_item) ||
                            item == m_objects_model->GetTopParent(frst_inst_item))
                        {
                            root_is_selected = true;
                            sels.Add(item);
                            break;
                        }
                    if (root_is_selected)
                        continue;

                    const Selection::InstanceIdxsList &instances = object.second;
                    for (const auto &inst : instances)
                        sels.Add(m_objects_model->GetItemByInstanceId(object.first, inst));
                }
            }
        }
    }
    else if (selection.is_any_volume() || selection.is_any_modifier())
    {
        for (auto idx : selection.get_volume_idxs())
        {
            const auto gl_vol = selection.get_volume(idx);
            if (gl_vol->volume_idx() >= 0)
            {
                // Only add GLVolumes with non-negative volume_ids. GLVolumes with negative volume ids
                // are not associated with ModelVolumes, but they are temporarily generated by the backend.
                int obj_idx = gl_vol->object_idx();
                int vol_idx = gl_vol->volume_idx();
                assert(obj_idx >= 0 && vol_idx >= 0);
                if (object(obj_idx)->volumes[vol_idx]->is_cut_connector())
                    sels.Add(m_objects_model->GetInfoItemByType(m_objects_model->GetItemById(obj_idx),
                                                                InfoItemType::CutConnectors));
                else
                    sels.Add(m_objects_model->GetItemByVolumeId(obj_idx, vol_idx));
            }
        }
        m_selection_mode = smVolume;
    }
    else if (selection.is_single_full_instance() || selection.is_multiple_full_instance())
    {
        for (auto idx : selection.get_instance_idxs())
        {
            sels.Add(m_objects_model->GetItemByInstanceId(selection.get_object_idx(), idx));
        }
    }
    else if (selection.is_mixed())
    {
        const Selection::ObjectIdxsToInstanceIdxsMap &objects_content_list = selection.get_content();

        for (auto idx : selection.get_volume_idxs())
        {
            const auto gl_vol = selection.get_volume(idx);
            const auto &glv_obj_idx = gl_vol->object_idx();
            const auto &glv_ins_idx = gl_vol->instance_idx();

            bool is_selected = false;

            for (auto obj_ins : objects_content_list)
            {
                if (obj_ins.first == glv_obj_idx)
                {
                    if (obj_ins.second.find(glv_ins_idx) != obj_ins.second.end() &&
                        !selection.is_from_single_instance()) // a case when volumes of different types are selected
                    {
                        if (glv_ins_idx == 0 && (*m_objects)[glv_obj_idx]->instances.size() == 1)
                            sels.Add(m_objects_model->GetItemById(glv_obj_idx));
                        else
                            sels.Add(m_objects_model->GetItemByInstanceId(glv_obj_idx, glv_ins_idx));

                        is_selected = true;
                        break;
                    }
                }
            }

            if (is_selected)
                continue;

            const auto &glv_vol_idx = gl_vol->volume_idx();
            if (glv_vol_idx == 0 && (*m_objects)[glv_obj_idx]->volumes.size() == 1)
                sels.Add(m_objects_model->GetItemById(glv_obj_idx));
            else
                sels.Add(m_objects_model->GetItemByVolumeId(glv_obj_idx, glv_vol_idx));
        }
    }

    if (sels.size() == 0)
        m_selection_mode = smUndef;

    if (fix_cut_selection(sels) || is_connectors_item_selected(sels))
    {
        m_prevent_list_events = true;

        // If some part is selected, unselect all items except of selected parts of the current object
        UnselectAll();
        SetSelections(sels);

        m_prevent_list_events = false;

        // update object selection on Plater
        if (!m_prevent_canvas_selection_update)
            update_selections_on_canvas();

        // to update the toolbar and info sizer
        if (!GetSelection() || m_objects_model->GetItemType(GetSelection()) == itObject ||
            is_connectors_item_selected())
        {
            auto event = SimpleEvent(EVT_OBJ_LIST_OBJECT_SELECT);
            event.SetEventObject(this);
            wxPostEvent(this, event);
        }
        part_selection_changed();
    }
    else
    {
        select_items(sels);

        // Scroll selected Item in the middle of an object list
        ensure_current_item_visible();
    }
}

void ObjectList::update_selections_on_canvas()
{
    Selection &selection = wxGetApp().plater()->canvas3D()->get_selection();

    // The Preview draws this selection's bounding box and is not repainted by the Prepare canvas's render().
    auto refresh_preview = []()
    {
        if (wxGetApp().plater()->is_preview_shown())
            wxGetApp().plater()->get_current_canvas3D()->set_as_dirty();
    };

    const int sel_cnt = GetSelectedItemsCount();
    if (sel_cnt == 0)
    {
        selection.remove_all();
        wxGetApp().plater()->canvas3D()->update_gizmos_on_off_state();
        refresh_preview();
        return;
    }

    std::vector<unsigned int> volume_idxs;
    Selection::EMode mode = Selection::Volume;
    bool single_selection = sel_cnt == 1;
    auto add_to_selection = [this, &volume_idxs, &single_selection](const wxDataViewItem &item,
                                                                    const Selection &selection, int instance_idx,
                                                                    Selection::EMode &mode)
    {
        const ItemType &type = m_objects_model->GetItemType(item);
        const int obj_idx = m_objects_model->GetObjectIdByItem(item);

        if (type == itVolume)
        {
            const int vol_idx = m_objects_model->GetVolumeIdByItem(item);
            std::vector<unsigned int> idxs = selection.get_volume_idxs_from_volume(obj_idx, std::max(instance_idx, 0),
                                                                                   vol_idx);
            volume_idxs.insert(volume_idxs.end(), idxs.begin(), idxs.end());
        }
        else if (type == itInstance)
        {
            const int inst_idx = m_objects_model->GetInstanceIdByItem(item);
            mode = Selection::Instance;
            std::vector<unsigned int> idxs = selection.get_volume_idxs_from_instance(obj_idx, inst_idx);
            volume_idxs.insert(volume_idxs.end(), idxs.begin(), idxs.end());
        }
        else if (type == itInfo)
        {
            if (m_objects_model->GetInfoItemType(item) == InfoItemType::CutConnectors)
            {
                mode = Selection::Volume;

                // When selecting CutConnectors info item, select all object volumes, which are marked as a connector
                const ModelObject *obj = object(obj_idx);
                for (unsigned int vol_idx = 0; vol_idx < obj->volumes.size(); vol_idx++)
                    if (obj->volumes[vol_idx]->is_cut_connector())
                    {
                        std::vector<unsigned int> idxs =
                            selection.get_volume_idxs_from_volume(obj_idx, std::max(instance_idx, 0), vol_idx);
                        volume_idxs.insert(volume_idxs.end(), idxs.begin(), idxs.end());
                    }
            }
            else
            {
                // When selecting an info item, select one instance of the
                // respective object - a gizmo may want to be opened.
                int inst_idx = selection.get_instance_idx();
                int scene_obj_idx = selection.get_object_idx();
                mode = Selection::Instance;
                // select first instance, unless an instance of the object is already selected
                if (scene_obj_idx == -1 || inst_idx == -1 || scene_obj_idx != obj_idx)
                    inst_idx = 0;
                std::vector<unsigned int> idxs = selection.get_volume_idxs_from_instance(obj_idx, inst_idx);
                volume_idxs.insert(volume_idxs.end(), idxs.begin(), idxs.end());
            }
        }
        else
        {
            mode = Selection::Instance;
            single_selection &= (obj_idx != selection.get_object_idx());
            std::vector<unsigned int> idxs = selection.get_volume_idxs_from_object(obj_idx);
            volume_idxs.insert(volume_idxs.end(), idxs.begin(), idxs.end());
        }
    };

    // stores current instance idx before to clear the selection
    int instance_idx = selection.get_instance_idx();

    if (sel_cnt == 1)
    {
        wxDataViewItem item = GetSelection();
        if (m_objects_model->GetInfoItemType(item) == InfoItemType::CutConnectors)
            selection.remove_all();
        if (m_objects_model->GetItemType(item) & (itInstanceRoot | itLayerRoot | itLayer))
            add_to_selection(m_objects_model->GetParent(item), selection, instance_idx, mode);
        else
            add_to_selection(item, selection, instance_idx, mode);
    }
    else
    {
        wxDataViewItemArray sels;
        GetSelections(sels);

        // clear selection before adding new elements
        selection.clear(); //OR remove_all()?

        for (auto item : sels)
        {
            add_to_selection(item, selection, instance_idx, mode);
        }
    }

    if (selection.contains_all_volumes(volume_idxs))
    {
        // remove
        volume_idxs = selection.get_missing_volume_idxs_from(volume_idxs);
        if (volume_idxs.size() > 0)
            selection.remove_volumes(mode, volume_idxs);
    }
    else
    {
        // add
        // to avoid lost of some volumes in selection
        // check non-selected volumes only if selection mode wasn't changed
        // OR there is no single selection
        if (selection.get_mode() == mode || !single_selection)
            volume_idxs = selection.get_unselected_volume_idxs_from(volume_idxs);
        selection.add_volumes(mode, volume_idxs, single_selection);
    }

    GLCanvas3D *canvas = wxGetApp().plater()->canvas3D();
    canvas->update_gizmos_on_off_state();
    canvas->check_volumes_outside_state();
    canvas->render();
    refresh_preview();
}

void ObjectList::select_item(const wxDataViewItem &item)
{
    if (!item.IsOk())
    {
        return;
    }

    m_prevent_list_events = true;

    UnselectAll();
    Select(item);
    part_selection_changed();

    m_prevent_list_events = false;
}

void ObjectList::select_item(std::function<wxDataViewItem()> get_item)
{
    if (!get_item)
        return;

    m_prevent_list_events = true;

    wxDataViewItem item = get_item();
    if (item.IsOk())
    {
        UnselectAll();
        Select(item);
        part_selection_changed();
    }

    m_prevent_list_events = false;
}

void ObjectList::select_items(const wxDataViewItemArray &sels)
{
    m_prevent_list_events = true;

    m_last_selected_item = sels.empty() ? wxDataViewItem(nullptr) : sels.back();

    UnselectAll();
    SetSelections(sels);
    part_selection_changed();

    m_prevent_list_events = false;
}

void ObjectList::select_all()
{
    SelectAll();
    selection_changed();
}

void ObjectList::select_item_all_children()
{
    wxDataViewItemArray sels;

    // There is no selection before OR some object is selected   =>  select all objects
    if (!GetSelection() || m_objects_model->GetItemType(GetSelection()) == itObject)
    {
        for (size_t i = 0; i < m_objects->size(); i++)
            sels.Add(m_objects_model->GetItemById(i));
        m_selection_mode = smInstance;
    }
    else
    {
        const auto item = GetSelection();
        const ItemType item_type = m_objects_model->GetItemType(item);
        // Some volume/layer/instance is selected    =>  select all volumes/layers/instances inside the current object
        if (item_type & (itVolume | itInstance | itLayer))
            m_objects_model->GetChildren(m_objects_model->GetParent(item), sels);

        m_selection_mode = item_type & itVolume ? smVolume : item_type & itLayer ? smLayer : smInstance;
    }

    SetSelections(sels);
    selection_changed();
}

// update selection mode for non-multiple selection
void ObjectList::update_selection_mode()
{
    m_selected_layers_range_idx = -1;
    // All items are unselected
    if (!GetSelection())
    {
        m_last_selected_item = wxDataViewItem(nullptr);
        m_selection_mode = smUndef;
        return;
    }

    const ItemType type = m_objects_model->GetItemType(GetSelection());
    m_selection_mode = type & itLayer ? smLayer : type & itVolume ? smVolume : smInstance;
}

// check last selected item. If is it possible to select it
bool ObjectList::check_last_selection(wxString &msg_str)
{
    if (!m_last_selected_item)
        return true;

    const bool is_shift_pressed = wxGetKeyState(WXK_SHIFT);

    /* We can't mix Volumes, Layers and Objects/Instances.
     * So, show information about it
     */
    const ItemType type = m_objects_model->GetItemType(m_last_selected_item);

    // check a case of a selection of the same type items from different Objects
    auto impossible_multi_selection = [type, this](const ItemType item_type, const SELECTION_MODE selection_mode)
    {
        if (!(type & item_type && m_selection_mode & selection_mode))
            return false;

        wxDataViewItemArray sels;
        GetSelections(sels);
        for (const auto &sel : sels)
            if (sel != m_last_selected_item &&
                m_objects_model->GetTopParent(sel) != m_objects_model->GetTopParent(m_last_selected_item))
                return true;

        return false;
    };

    if (impossible_multi_selection(itVolume, smVolume) || impossible_multi_selection(itLayer, smLayer) ||
        (type & itVolume && !(m_selection_mode & smVolume)) || (type & itLayer && !(m_selection_mode & smLayer)) ||
        (type & itInstance && !(m_selection_mode & smInstance)))
    {
        // Inform user why selection isn't completed
        const wxString item_type = m_selection_mode & smInstance ? _(L("Object or Instance"))
                                   : m_selection_mode & smVolume ? _(L("Part"))
                                                                 : _(L("Layer"));

        msg_str = wxString::Format(_(L("Unsupported selection")) + "\n\n" +
                                       _(L("You started your selection with %s Item.")) + "\n" +
                                       _(L("In this mode you can select only other %s Items%s")),
                                   item_type, item_type,
                                   m_selection_mode == smInstance ? "." : " " + _(L("of a current Object")));

        // Unselect last selected item, if selection is without SHIFT
        if (!is_shift_pressed)
        {
            Unselect(m_last_selected_item);
            show_info(this, msg_str, _(L("Info")));
        }

        return is_shift_pressed;
    }

    return true;
}

void ObjectList::fix_multiselection_conflicts()
{
    if (GetSelectedItemsCount() <= 1)
    {
        update_selection_mode();
        return;
    }

    wxString msg_string;
    if (!check_last_selection(msg_string))
        return;

    m_prevent_list_events = true;

    wxDataViewItemArray sels;
    GetSelections(sels);

    if (m_selection_mode & (smVolume | smLayer))
    {
        // identify correct parent of the initial selected item
        const wxDataViewItem &parent = m_objects_model->GetParent(m_last_selected_item == sels.front() ? sels.back()
                                                                                                       : sels.front());

        sels.clear();
        wxDataViewItemArray children; // selected volumes from current parent
        m_objects_model->GetChildren(parent, children);

        const ItemType item_type = m_selection_mode & smVolume ? itVolume : itLayer;

        for (const auto &child : children)
            if (IsSelected(child) && m_objects_model->GetItemType(child) & item_type)
                sels.Add(child);

        // If some part is selected, unselect all items except of selected parts of the current object
        UnselectAll();
        SetSelections(sels);
    }
    else
    {
        for (const auto &item : sels)
        {
            if (!IsSelected(item)) // if this item is unselected now (from previous actions)
                continue;

            const wxDataViewItem &parent = m_objects_model->GetParent(item);
            if (parent != wxDataViewItem(nullptr) && IsSelected(parent))
                Unselect(parent);
            else
            {
                wxDataViewItemArray unsels;
                m_objects_model->GetAllChildren(item, unsels);
                for (const auto &unsel_item : unsels)
                    Unselect(unsel_item);
            }

            if (m_objects_model->GetItemType(item) & itVolume)
                Unselect(item);

            m_selection_mode = smInstance;
        }
    }

    if (!msg_string.IsEmpty())
        show_info(this, msg_string, _(L("Info")));

    if (!IsSelected(m_last_selected_item))
        m_last_selected_item = wxDataViewItem(nullptr);

    m_prevent_list_events = false;
}

bool ObjectList::fix_cut_selection(wxDataViewItemArray &sels)
{
    if (wxGetApp().plater()->canvas3D()->get_gizmos_manager().get_current_type() == GLGizmosManager::Scale)
    {
        for (const auto &item : sels)
        {
            if (m_objects_model->GetItemType(item) & (itInstance | itObject))
            {
                bool is_instance_selection = m_objects_model->GetItemType(item) & itInstance;

                int object_idx = m_objects_model->GetObjectIdByItem(item);
                int inst_idx = is_instance_selection ? m_objects_model->GetInstanceIdByItem(item) : 0;

                if (auto obj = object(object_idx); obj->is_cut())
                {
                    sels.Clear();

                    auto cut_id = obj->cut_id;

                    int objects_cnt = int((*m_objects).size());
                    for (int obj_idx = 0; obj_idx < objects_cnt; ++obj_idx)
                    {
                        auto object = (*m_objects)[obj_idx];
                        if (object->is_cut() && object->cut_id.has_same_id(cut_id))
                            sels.Add(is_instance_selection ? m_objects_model->GetItemByInstanceId(obj_idx, inst_idx)
                                                           : m_objects_model->GetItemById(obj_idx));
                    }
                    return true;
                }
            }
        }
    }
    return false;
}

void ObjectList::fix_cut_selection()
{
    wxDataViewItemArray sels;
    GetSelections(sels);
    if (fix_cut_selection(sels))
    {
        m_prevent_list_events = true;

        // If some part is selected, unselect all items except of selected parts of the current object
        UnselectAll();
        SetSelections(sels);

        m_prevent_list_events = false;
    }
}

ModelVolume *ObjectList::get_selected_model_volume()
{
    wxDataViewItem item = GetSelection();
    if (!item)
        return nullptr;
    if (m_objects_model->GetItemType(item) != itVolume)
    {
        if (m_objects_model->GetItemType(m_objects_model->GetParent(item)) == itVolume)
            item = m_objects_model->GetParent(item);
        else
            return nullptr;
    }

    const auto vol_idx = m_objects_model->GetVolumeIdByItem(item);
    const auto obj_idx = get_selected_obj_idx();
    if (vol_idx < 0 || obj_idx < 0)
        return nullptr;

    return (*m_objects)[obj_idx]->volumes[vol_idx];
}

void ObjectList::change_part_type()
{
    // Refused while a calibration test is open, before the dialog
    if (wxGetApp().plater()->calibration_refuses("part_type"))
        return;

    ModelVolume *volume = get_selected_model_volume();
    if (!volume)
        return;

    const int obj_idx = get_selected_obj_idx();
    if (obj_idx < 0)
        return;

    const ModelVolumeType type = volume->type();
    const ModelObject *obj = object(obj_idx);
    if (type == ModelVolumeType::MODEL_PART)
    {
        int model_part_cnt = 0;
        for (auto vol : obj->volumes)
        {
            if (vol->type() == ModelVolumeType::MODEL_PART)
                ++model_part_cnt;
        }

        if (model_part_cnt == 1)
        {
            DSKY::show_error(nullptr, _(L("You can't change a type of the last solid part of the object.")));
            return;
        }
    }

    const bool is_cut_object = obj->is_cut();
    wxArrayString names;
    std::vector<ModelVolumeType> types;
    types.reserve(5);
    if (!is_cut_object)
    {
        for (const wxString &name : {_L("Part"), _L("Negative Volume")})
            names.Add(name);
        for (const ModelVolumeType type_id : {ModelVolumeType::MODEL_PART, ModelVolumeType::NEGATIVE_VOLUME})
            types.emplace_back(type_id);
    }

    names.Add(_L("Modifier"));
    types.emplace_back(ModelVolumeType::PARAMETER_MODIFIER);

    // is not embossed(SVG or Text)
    if (!volume->emboss_shape.has_value())
    {
        for (const wxString &name : {_L("Support Blocker"), _L("Support Enforcer")})
            names.Add(name);
        for (const ModelVolumeType type_id : {ModelVolumeType::SUPPORT_BLOCKER, ModelVolumeType::SUPPORT_ENFORCER})
            types.emplace_back(type_id);
    }

    int selection = 0;
    if (auto it = std::find(types.begin(), types.end(), type); it != types.end())
        selection = it - types.begin();

    auto choice = wxGetApp().GetSingleChoiceIndex(_L("Type:"), _L("Select type of part"), names, selection);
    const auto new_type = choice >= 0 ? types[choice] : ModelVolumeType::INVALID;

    if (new_type == type || new_type == ModelVolumeType::INVALID)
        return;

    take_snapshot(_L("Change Part Type"));

    volume->set_type(new_type);
    wxDataViewItemArray sel = reorder_volumes_and_get_selection(obj_idx, [volume](const ModelVolume *vol)
                                                                { return vol == volume; });
    if (!sel.IsEmpty())
        select_item(sel.front());
}

void ObjectList::last_volume_is_deleted(const int obj_idx)
{
    if (obj_idx < 0 || size_t(obj_idx) >= m_objects->size() || (*m_objects)[obj_idx]->volumes.size() != 1)
        return;
    // The list's own fill raises this too: an object of the open calibration test keeps what its builder wrote
    if (is_calibration_object((*m_objects)[obj_idx]))
        return;

    auto volume = (*m_objects)[obj_idx]->volumes.front();

    // clear volume's config values
    volume->config.reset();

    // set a default extruder value, since user can't add it manually
    volume->config.set_key_value("extruder", new ConfigOptionInt(0));
}

// A print preset change: the selected object's settings digest and the open override panel follow it
// A print preset change: the open override panel follows it
void ObjectList::update_and_show_object_settings_item()
{
    if (wxGetApp().obj_settings()->is_open())
        wxGetApp().obj_settings()->refresh();
}

void ObjectList::open_overrides(const wxDataViewItem &item)
{
    if (!item.IsOk())
        return;
    const wxDataViewItem target = item;
    OverrideScope scope;
    if (!ObjectSettings::scope_of(target, scope))
        return;

    if (!(GetSelectedItemsCount() == 1 && GetSelection() == target))
    {
        select_item(target);
        if (!m_prevent_canvas_selection_update)
            update_selections_on_canvas();
    }
    // Already open for the item (the selection change opened it): nothing to do
    if (wxGetApp().obj_settings()->is_open_for(target))
        return;

    Sidebar &sidebar = wxGetApp().sidebar();
    RedrawLock no_redraw(&sidebar);
    const bool open = wxGetApp().obj_settings()->open_for(target);
    if (open)
    {
        m_config = &get_item_config(target);
        wxGetApp().obj_manipul()->UpdateAndShow(false);
        wxGetApp().obj_layers()->UpdateAndShow(false);
    }
    sidebar.set_object_settings_mode(open);
    sidebar.Layout();
}

void ObjectList::close_overrides()
{
    Sidebar &sidebar = wxGetApp().sidebar();
    RedrawLock no_redraw(&sidebar);
    wxGetApp().obj_settings()->close();
    sidebar.set_object_settings_mode(false);
    // The manipulation or layer panel of the selected item returns
    part_selection_changed();
    sidebar.Layout();
}

void ObjectList::update_object_list_by_printer_technology()
{
    m_prevent_canvas_selection_update = true;
    wxDataViewItemArray sel;
    GetSelections(sel); // stash selection

    wxDataViewItemArray object_items;
    m_objects_model->GetChildren(wxDataViewItem(nullptr), object_items);

    for (auto &object_item : object_items)
    {
        const int obj_idx = m_objects_model->GetObjectIdByItem(object_item);
        // update custom supports info
        update_info_items(obj_idx, &sel);

        update_override_column(object_item);

        // Update settings for Volumes
        wxDataViewItemArray all_object_subitems;
        m_objects_model->GetChildren(object_item, all_object_subitems);

        bool was_selected_some_subitem = false;
        for (auto item : all_object_subitems)
            if (m_objects_model->GetItemType(item) & itVolume)
            {
                if (sel.Index(item) != wxNOT_FOUND)
                {
                    sel.Remove(item);
                    was_selected_some_subitem = true;
                }
            }
        if (was_selected_some_subitem)
            sel.Add(object_item);

        // Update volumes list in respect to the print mode
        add_volumes_to_object_in_list(obj_idx);

        // Update Layers Items
        wxDataViewItem layers_item = m_objects_model->GetLayerRootItem(object_item);
        if (!layers_item)
            layers_item = add_layer_root_item(object_item);
        else
        {
            wxDataViewItemArray all_obj_layers;
            m_objects_model->GetChildren(layers_item, all_obj_layers);

            for (auto item : all_obj_layers)
                update_override_column(item);
        }
    }

    // restore selection:
    SetSelections(sel);
    m_prevent_canvas_selection_update = false;

    update_selections_on_canvas();
}

void ObjectList::instances_to_separated_object(const int obj_idx, const std::set<int> &inst_idxs)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("instances_to_object"))
        return;

    if ((*m_objects)[obj_idx]->instances.size() == inst_idxs.size())
    {
        instances_to_separated_objects(obj_idx);
        return;
    }

    // create new object from selected instance
    ModelObject *model_object = (*m_objects)[obj_idx]->get_model()->add_object(*(*m_objects)[obj_idx]);
    for (int inst_idx = int(model_object->instances.size()) - 1; inst_idx >= 0; inst_idx--)
    {
        if (find(inst_idxs.begin(), inst_idxs.end(), inst_idx) != inst_idxs.end())
            continue;
        model_object->delete_instance(inst_idx);
    }

    // Add new object to the object_list
    const size_t new_obj_indx = static_cast<size_t>(m_objects->size() - 1);
    add_object_to_list(new_obj_indx);

    for (std::set<int>::const_reverse_iterator it = inst_idxs.rbegin(); it != inst_idxs.rend(); ++it)
    {
        // delete selected instance from the object
        del_subobject_from_object(obj_idx, *it, itInstance);
        delete_instance_from_list(obj_idx, *it);
    }

    // update printable state for new volumes on canvas3D
    wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_object(new_obj_indx);
    update_info_items(new_obj_indx);
}

void ObjectList::instances_to_separated_objects(const int obj_idx)
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("instances_to_objects"))
        return;

    const int inst_cnt = (*m_objects)[obj_idx]->instances.size();

    std::vector<size_t> object_idxs;

    for (int i = inst_cnt - 1; i > 0; i--)
    {
        // create new object from initial
        ModelObject *object = (*m_objects)[obj_idx]->get_model()->add_object(*(*m_objects)[obj_idx]);
        for (int inst_idx = object->instances.size() - 1; inst_idx >= 0; inst_idx--)
        {
            if (inst_idx == i)
                continue;
            // delete unnecessary instances
            object->delete_instance(inst_idx);
        }

        // Add new object to the object_list
        const size_t new_obj_indx = static_cast<size_t>(m_objects->size() - 1);
        add_object_to_list(new_obj_indx);
        object_idxs.push_back(new_obj_indx);

        // delete current instance from the initial object
        del_subobject_from_object(obj_idx, i, itInstance);
        delete_instance_from_list(obj_idx, i);
    }

    // update printable state for new volumes on canvas3D
    wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_objects(object_idxs);
    for (size_t object : object_idxs)
        update_info_items(object);
}

void ObjectList::split_instances()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("split_instances"))
        return;

    const Selection &selection = scene_selection();
    const int obj_idx = selection.get_object_idx();
    if (obj_idx == -1)
        return;

    Plater::TakeSnapshot snapshot(wxGetApp().plater(), _(L("Instances to Separated Objects")));

    if (selection.is_single_full_object())
    {
        instances_to_separated_objects(obj_idx);
        return;
    }

    const int inst_idx = selection.get_instance_idx();
    const std::set<int> inst_idxs = inst_idx < 0 ? selection.get_instance_idxs() : std::set<int>{inst_idx};

    instances_to_separated_object(obj_idx, inst_idxs);
}

void ObjectList::rename_item()
{
    // Refused while a calibration test is open, before the dialog
    if (wxGetApp().plater()->calibration_refuses("rename_item"))
        return;

    const wxDataViewItem item = GetSelection();
    auto type = m_objects_model->GetItemType(item);
    if (!item || !(type & (itVolume | itObject)))
        return;

    wxString input_name = m_objects_model->GetName(item);
    if (ModelObject *obj = object(m_objects_model->GetObjectIdByItem(item)))
    {
        // if there is text item to editing, than edit just a name without Text marker
        if (type == itObject && obj->is_text())
            input_name = from_u8(obj->name);
    }

    const wxString new_name = wxGetTextFromUser(_L("Enter new name") + ":", _L("Renaming"), input_name, this);

    if (new_name.IsEmpty())
        return;

    if (has_illegal_characters(new_name))
    {
        show_illegal_characters_warning(this);
        return;
    }

    if (m_objects_model->SetName(new_name, item))
        update_name_in_model(item);
}

void ObjectList::fix_through_winsdk()
{
    // Refused while a calibration test is open: the repair never stores the model
    if (wxGetApp().plater()->calibration_refuses("repair"))
        return;

    // Do not fix anything when a gizmo is open. There might be issues with updates
    // and what is worse, the snapshot time would refer to the internal stack.
    if (!wxGetApp().plater()->canvas3D()->get_gizmos_manager().check_gizmos_closed_except(GLGizmosManager::Undefined))
        return;

    //          model_name
    std::vector<std::string> succes_models;
    //                   model_name     failing reason
    std::vector<std::pair<std::string, std::string>> failed_models;

    std::vector<int> obj_idxs, vol_idxs;
    get_selection_indexes(obj_idxs, vol_idxs);

    std::vector<std::string> model_names;

    // clear selections from the non-broken models if any exists
    // and than fill names of models to repairing
    if (vol_idxs.empty())
    {
#if !FIX_THROUGH_WINSDK_ALWAYS
        for (int i = int(obj_idxs.size()) - 1; i >= 0; --i)
            if (ModelProcessing::get_repaired_errors_count(object(obj_idxs[i])) == 0)
                obj_idxs.erase(obj_idxs.begin() + i);
#endif // FIX_THROUGH_WINSDK_ALWAYS
        for (int obj_idx : obj_idxs)
            model_names.push_back(object(obj_idx)->name);
    }
    else
    {
        ModelObject *obj = object(obj_idxs.front());
#if !FIX_THROUGH_WINSDK_ALWAYS
        for (int i = int(vol_idxs.size()) - 1; i >= 0; --i)
            if (ModelProcessing::get_repaired_errors_count(obj, vol_idxs[i]) == 0)
                vol_idxs.erase(vol_idxs.begin() + i);
#endif // FIX_THROUGH_WINSDK_ALWAYS
        for (int vol_idx : vol_idxs)
            model_names.push_back(obj->volumes[vol_idx]->name);
    }

    auto plater = wxGetApp().plater();

    auto fix_and_update_progress =
        [this, plater, model_names](const int obj_idx, const int vol_idx, int model_idx, wxProgressDialog &progress_dlg,
                                    std::vector<std::string> &succes_models,
                                    std::vector<std::pair<std::string, std::string>> &failed_models)
    {
        const std::string &model_name = model_names[model_idx];
        wxString msg = _L("Repairing model");
        if (model_names.size() == 1)
            msg += ": " + from_u8(model_name) + "\n";
        else
        {
            msg += ":\n";
            for (int i = 0; i < int(model_names.size()); ++i)
                msg += (i == model_idx ? " > " : "   ") + from_u8(model_names[i]) + "\n";
            msg += "\n";
        }

        plater->clear_before_change_mesh(obj_idx,
                                         _u8L("Custom supports, seams, fuzzy skin and multimaterial painting were "
                                              "removed after repairing the mesh."));
        std::string res;
        if (!fix_model_by_win10_sdk_gui(*(object(obj_idx)), vol_idx, progress_dlg, msg, res))
            return false;
        wxGetApp().plater()->changed_mesh(obj_idx);

        plater->changed_mesh(obj_idx);

        if (res.empty())
            succes_models.push_back(model_name);
        else
            failed_models.push_back({model_name, res});

        update_item_error_icon(obj_idx, vol_idx);
        update_info_items(obj_idx);

        return true;
    };

    Plater::TakeSnapshot snapshot(plater, _L("Fix by Windows repair algorithm"));

    // Open a progress dialog.
    wxProgressDialog progress_dlg(_L("Fixing by Windows repair algorithm"), "", 100, find_toplevel_parent(plater),
                                  wxPD_AUTO_HIDE | wxPD_APP_MODAL | wxPD_CAN_ABORT);
    int model_idx{0};
    if (vol_idxs.empty())
    {
        int vol_idx{-1};
        for (int obj_idx : obj_idxs)
        {
#if !FIX_THROUGH_WINSDK_ALWAYS
            if (ModelProcessing::get_repaired_errors_count(object(obj_idx), vol_idx) == 0)
                continue;
#endif // FIX_THROUGH_WINSDK_ALWAYS
            if (!fix_and_update_progress(obj_idx, vol_idx, model_idx, progress_dlg, succes_models, failed_models))
                break;
            model_idx++;
        }
    }
    else
    {
        int obj_idx{obj_idxs.front()};
        for (int vol_idx : vol_idxs)
        {
            if (!fix_and_update_progress(obj_idx, vol_idx, model_idx, progress_dlg, succes_models, failed_models))
                break;
            model_idx++;
        }
    }
    // Close the progress dialog
    progress_dlg.Update(100, "");

    // Show info notification
    wxString msg = MenuFactory::get_repaire_result_message(succes_models, failed_models);
    plater->get_notification_manager()->push_notification(
        NotificationType::RepairFinished, NotificationManager::NotificationLevel::PrintInfoShortNotificationLevel,
        into_u8(msg));
}

void ObjectList::simplify()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("simplify"))
        return;

    auto plater = wxGetApp().plater();
    GLGizmosManager &gizmos_mgr = plater->canvas3D()->get_gizmos_manager();

    // Do not simplify when a gizmo is open. There might be issues with updates
    // and what is worse, the snapshot time would refer to the internal stack.
    if (!gizmos_mgr.check_gizmos_closed_except(GLGizmosManager::EType::Simplify))
        return;

    if (gizmos_mgr.get_current_type() == GLGizmosManager::Simplify)
    {
        // close first
        gizmos_mgr.open_gizmo(GLGizmosManager::EType::Simplify);
    }
    gizmos_mgr.open_gizmo(GLGizmosManager::EType::Simplify);
}

void ObjectList::update_item_error_icon(const int obj_idx, const int vol_idx) const
{
    auto obj = object(obj_idx);
    if (wxDataViewItem obj_item = m_objects_model->GetItemById(obj_idx))
    {
        const std::string &icon_name = get_warning_icon_name(ModelProcessing::get_object_mesh_stats(obj));
        m_objects_model->UpdateWarningIcon(obj_item, icon_name);
    }

    if (vol_idx < 0)
        return;

    if (wxDataViewItem vol_item = m_objects_model->GetItemByVolumeId(obj_idx, vol_idx))
    {
        const std::string &icon_name = get_warning_icon_name(obj->volumes[vol_idx]->mesh().stats());
        m_objects_model->UpdateWarningIcon(vol_item, icon_name);
    }
}

void ObjectList::msw_rescale()
{
    set_min_height();

    const int em = wxGetApp().em_unit();

    // Update fixed column widths for DPI scaling
    const int print_width = 3 * em;
    const int extruder_width = 9 * em;
    const int editing_width = 6 * em;

    GetColumn(colName)->SetWidth(15 * em);
    GetColumn(colPrint)->SetWidth(print_width);
    GetColumn(colExtruder)->SetWidth(extruder_width);
    GetColumn(colEditing)->SetWidth(editing_width);

    // Update stored fixed width for resize calculation
    m_fixed_columns_width = print_width + extruder_width + editing_width;

    Layout();
}

void ObjectList::sys_color_changed()
{
    wxGetApp().UpdateDVCDarkUI(this, true);

    // update existing items with bitmaps
    m_objects_model->UpdateBitmaps();

    Layout();

#ifdef _WIN32
    // Force a non-client repaint so the themed border (ObjectListBorderSubclassProc) refreshes for the new theme.
    ::RedrawWindow((HWND) GetHWND(), nullptr, nullptr, RDW_FRAME | RDW_INVALIDATE | RDW_UPDATENOW);
#endif
}

void ObjectList::ItemValueChanged(wxDataViewEvent &event)
{
    if (event.GetColumn() == colName)
        update_name_in_model(event.GetItem());
    else if (event.GetColumn() == colExtruder)
    {
        wxDataViewItem item = event.GetItem();
        if (m_objects_model->GetItemType(item) == itObject)
            m_objects_model->UpdateVolumesExtruderBitmap(item);
        update_extruder_in_config(item);
    }
}

void ObjectList::OnEditingStarted(wxDataViewEvent &event)
{
    m_is_editing_started = true;
#ifdef __WXMSW__
    // Workaround for entering the column editing mode on Windows. Simulate keyboard enter when another column of the active line is selected.
    // Here the last active column is forgotten, so when leaving the editing mode, the next mouse click will not enter the editing mode of the newly selected column.
    m_last_selected_column = -1;
#endif //__WXMSW__
}

void ObjectList::OnEditingDone(wxDataViewEvent &event)
{
    if (!m_is_editing_started)
        return;

    m_is_editing_started = false;
    if (event.GetColumn() != colName)
        return;

    const auto renderer = dynamic_cast<BitmapTextRenderer *>(GetColumn(colName)->GetRenderer());

    if (renderer->WasCanceled())
        wxTheApp->CallAfter([this] { show_illegal_characters_warning(this); });

#ifdef __WXMSW__
    // Workaround for entering the column editing mode on Windows. Simulate keyboard enter when another column of the active line is selected.
    // Here the last active column is forgotten, so when leaving the editing mode, the next mouse click will not enter the editing mode of the newly selected column.
    m_last_selected_column = -1;
#endif //__WXMSW__

    Plater *plater = wxGetApp().plater();
    if (plater)
        plater->set_current_canvas_as_dirty();
}

void ObjectList::set_extruder_for_selected_items(const int extruder) const
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("set_extruder"))
        return;

    wxDataViewItemArray sels;
    GetSelections(sels);

    if (sels.empty())
        return;

    take_extruder_snapshot(_L("Change Extruders"), sels.front());

    for (const wxDataViewItem &item : sels)
    {
        ModelConfig &config = get_item_config(item);

        // A height range keeps its extruder key, 0 for the default extruder, as the list and the range panel read it
        if (m_objects_model->GetItemType(item) & itLayer)
            config.set_key_value("extruder", new ConfigOptionInt(extruder));
        else if (config.has("extruder"))
        {
            if (extruder == 0)
                config.erase("extruder");
            else
                config.set("extruder", extruder);
        }
        else if (extruder > 0)
            config.set_key_value("extruder", new ConfigOptionInt(extruder));

        const wxString extruder_str = extruder == 0 ? wxString(_(L("default")))
                                                    : wxString::Format("%d", config.extruder());

        auto const type = m_objects_model->GetItemType(item);

        /* We can change extruder for Object/Volume only.
         * So, if Instance is selected, get its Object item and change it
         */
        m_objects_model->SetExtruder(extruder_str, type & itInstance ? m_objects_model->GetTopParent(item) : item);

        const int obj_idx = type & itObject ? m_objects_model->GetIdByItem(item)
                                            : m_objects_model->GetIdByItem(m_objects_model->GetTopParent(item));

        wxGetApp().plater()->canvas3D()->ensure_on_bed(obj_idx, true);
    }

    // update scene
    wxGetApp().plater()->update();
}

wxDataViewItemArray ObjectList::reorder_volumes_and_get_selection(
    size_t obj_idx, std::function<bool(const ModelVolume *)> add_to_selection /* = nullptr*/)
{
    (*m_objects)[obj_idx]->sort_volumes(wxGetApp().app_config->get_bool("order_volumes"));

    wxDataViewItemArray items = add_volumes_to_object_in_list(obj_idx, std::move(add_to_selection));

    changed_object(int(obj_idx));

    return items;
}

void ObjectList::apply_volumes_order()
{
    if (!wxGetApp().app_config->get_bool("order_volumes") || !m_objects)
        return;

    for (size_t obj_idx = 0; obj_idx < m_objects->size(); obj_idx++)
        reorder_volumes_and_get_selection(obj_idx);
}

void ObjectList::update_after_undo_redo()
{
    m_prevent_canvas_selection_update = true;

    Plater::SuppressSnapshots suppress(wxGetApp().plater());

    // Unselect all objects before deleting them, so that no change of selection is emitted during deletion.

    /* To avoid execution of selection_changed() 
     * from wxEVT_DATAVIEW_SELECTION_CHANGED emitted from DeleteAll(), 
     * wrap this two functions into m_prevent_list_events *
     * */
    m_prevent_list_events = true;
    this->UnselectAll();
    m_objects_model->DeleteAll();
    m_prevent_list_events = false;

    size_t obj_idx = 0;
    std::vector<size_t> obj_idxs;
    obj_idxs.reserve(m_objects->size());
    while (obj_idx < m_objects->size())
    {
        add_object_to_list(obj_idx, false);
        obj_idxs.push_back(obj_idx);
        ++obj_idx;
    }

    update_selections();

    m_prevent_canvas_selection_update = false;

    // update printable states on canvas
    wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_objects(obj_idxs);
    // update scene
    wxGetApp().plater()->update();
}

void ObjectList::update_printable_state(int obj_idx, int instance_idx)
{
    ModelObject *object = (*m_objects)[obj_idx];

    const PrintIndicator printable = object->instances[instance_idx]->printable ? piPrintable : piUnprintable;
    if (object->instances.size() == 1)
        instance_idx = -1;

    m_objects_model->SetPrintableState(printable, obj_idx, instance_idx);
}

void ObjectList::toggle_printable_state()
{
    // Refused while a calibration test is open
    if (wxGetApp().plater()->calibration_refuses("printable"))
        return;

    wxDataViewItemArray sels;
    GetSelections(sels);
    if (sels.IsEmpty())
        return;

    wxDataViewItem frst_item = sels[0];

    ItemType type = m_objects_model->GetItemType(frst_item);
    if (!(type & (itObject | itInstance)))
        return;

    int obj_idx = m_objects_model->GetObjectIdByItem(frst_item);
    int inst_idx = type == itObject ? 0 : m_objects_model->GetInstanceIdByItem(frst_item);
    bool printable = !object(obj_idx)->instances[inst_idx]->printable;

    const wxString snapshot_text = sels.Count() > 1
                                       ? (printable ? _L("Set Printable group") : _L("Set Unprintable group"))
                                   : object(obj_idx)->instances.size() == 1
                                       ? format_wxstr("%1% %2%",
                                                      (printable ? _L("Set Printable") : _L("Set Unprintable")),
                                                      from_u8(object(obj_idx)->name))
                                       : (printable ? _L("Set Printable Instance") : _L("Set Unprintable Instance"));
    take_snapshot(snapshot_text);

    std::vector<size_t> obj_idxs;
    for (auto item : sels)
    {
        type = m_objects_model->GetItemType(item);
        if (!(type & (itObject | itInstance)))
            continue;

        obj_idx = m_objects_model->GetObjectIdByItem(item);
        ModelObject *obj = object(obj_idx);

        obj_idxs.emplace_back(static_cast<size_t>(obj_idx));

        // set printable value for selected instance/instances in object
        if (type == itInstance)
        {
            inst_idx = m_objects_model->GetInstanceIdByItem(item);
            obj->instances[m_objects_model->GetInstanceIdByItem(item)]->printable = printable;
        }
        else
            for (auto inst : obj->instances)
                inst->printable = printable;

        // update printable state in ObjectList
        m_objects_model->SetObjectPrintableState(printable ? piPrintable : piUnprintable, item);
    }

    sort(obj_idxs.begin(), obj_idxs.end());
    obj_idxs.erase(unique(obj_idxs.begin(), obj_idxs.end()), obj_idxs.end());

    // update printable state on canvas
    wxGetApp().plater()->canvas3D()->update_instance_printable_state_for_objects(obj_idxs);

    // update scene
    wxGetApp().plater()->update();
}

ModelObject *ObjectList::object(const int obj_idx) const
{
    if (obj_idx < 0)
        return nullptr;

    return (*m_objects)[obj_idx];
}

} //namespace DSKY
