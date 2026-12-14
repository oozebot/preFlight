///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ModernTabBar.hpp"
#include "Widgets/UIColors.hpp"
#include <wx/control.h>
#include <wx/dcclient.h>
#include <wx/sizer.h>
#include <wx/settings.h>
#include <wx/dcgraph.h>
#include <wx/graphics.h>
#include "GUI_App.hpp"
#include "MainFrame.hpp"
#include "luminary/presets/bundle/PresetBundle.hpp"
#include "luminary/config/catalog/PrintConfig.hpp"
#include <wx/menu.h>
#include "wxExtensions.hpp" // for em_unit
#include "Widgets/CustomMenu.hpp"
#include "Theme.hpp" // for preFlight theme colors
#include <wx/dcbuffer.h>
#include <wx/dialog.h>
#include <wx/utils.h>
#include <boost/log/trivial.hpp>
#include "luminary/presets/app_config/AppConfig.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
// The disabled Slice button's tooltip: the calibration test's notice and the active bed's status
#include "Plater.hpp"
#include "luminary/calibration/CalibrationPlate.hpp"
#include "luminary/model/beds/MultipleBeds.hpp"

#ifdef __WXGTK__
#include <glib.h>
#endif

namespace DSKY
{
using namespace Luminary;

// Time the pointer rests on the Export G-code button before its menu opens on hover. Safe range 100 to 400 ms.
static constexpr int EXPORT_MENU_HOVER_DELAY_MS = 180;

// Time the pointer may spend outside both the button and a hover-opened menu before the menu closes, so crossing
// from the button into the menu keeps it open. Safe range 150 to 500 ms.
static constexpr int EXPORT_MENU_LEAVE_GRACE_MS = 250;

// Time after a hover opened the menu during which a click on the button is ignored and the menu stays open, for a
// user who was already going to click. A later click closes it. Safe range 300 to 2000 ms.
static constexpr int EXPORT_MENU_CLICK_GRACE_MS = 1000;

// How often an open export menu checks where the pointer is
static constexpr int EXPORT_MENU_WATCH_INTERVAL_MS = 50;

static bool AnyMouseButtonDown()
{
    const wxMouseState mouse = wxGetMouseState();
    return mouse.LeftIsDown() || mouse.MiddleIsDown() || mouse.RightIsDown() || mouse.Aux1IsDown() ||
           mouse.Aux2IsDown();
}

// DPI scaling helper functions - use em_unit system for consistency with Sidebar
// At 100% DPI, em_unit() returns 10, so these return the base pixel values
static int GetScaledTabHeight()
{
    return static_cast<int>(3.6 * wxGetApp().em_unit()); // 36px at 100%
}

static int GetScaledButtonWidth()
{
    return static_cast<int>(12 * wxGetApp().em_unit()); // 120px at 100%
}

static int GetScaledMaxButtonWidth()
{
    return static_cast<int>(24 * wxGetApp().em_unit()); // 240px at 100%
}

static int GetScaledButtonHeight()
{
    return static_cast<int>(2.8 * wxGetApp().em_unit()); // 28px at 100%
}

static wxSize GetScaledButtonSize()
{
    return wxSize(GetScaledButtonWidth(), GetScaledButtonHeight());
}

static int GetScaledSliceButtonWidth()
{
    return static_cast<int>(16 * wxGetApp().em_unit()); // 160px at 100%
}

static wxSize GetScaledSliceButtonSize()
{
    return wxSize(GetScaledSliceButtonWidth(), GetScaledButtonHeight());
}

static int GetScaledCornerRadius()
{
    return static_cast<int>(0.8 * wxGetApp().em_unit()); // 8px at 100%
}

static int GetScaledSmallCornerRadius()
{
    return static_cast<int>(0.6 * wxGetApp().em_unit()); // 6px at 100%
}

static int GetScaledDropdownWidth()
{
    return GetScaledButtonHeight(); // Same as button height (28px at 100%)
}

static int GetScaledDotSize()
{
    return static_cast<int>(0.8 * wxGetApp().em_unit()); // 8px at 100%
}

static int GetScaledMargin()
{
    return wxGetApp().em_unit(); // 10px at 100%
}

static int GetScaledSmallMargin()
{
    return wxGetApp().em_unit() / 2; // 5px at 100%
}

static int GetScaledDotTextGap()
{
    return static_cast<int>(0.6 * wxGetApp().em_unit()); // 6px at 100%
}

static int GetScaledHMargin()
{
    return static_cast<int>(0.8 * wxGetApp().em_unit()); // 8px at 100%
}

// Measure text and return a button width clamped to [120px, 240px] (scaled)
static int GetButtonWidthForLabel(const wxString &label)
{
    int min_w = GetScaledButtonWidth();
    int max_w = GetScaledMaxButtonWidth();
    int padding = 2 * GetScaledHMargin();

    wxScreenDC dc;
    dc.SetFont(wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT));
    wxCoord tw = 0, th = 0;
    dc.GetTextExtent(label, &tw, &th);

    int needed = tw + padding;
    return std::min(std::max(needed, min_w), max_w);
}

static int GetScaledChevronPenWidth()
{
    return std::max(1, static_cast<int>(0.2 * wxGetApp().em_unit())); // 2px at 100%, min 1px
}

static int GetScaledChevronOffset()
{
    return static_cast<int>(0.2 * wxGetApp().em_unit()); // 2px at 100%
}

static int GetScaledChevronArrowSize()
{
    return static_cast<int>(0.4 * wxGetApp().em_unit()); // 4px at 100%
}

ModernTabBar::ModernTabBar(wxWindow *parent)
    : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, GetScaledTabHeight()))
{
    UpdateColors();
    SetBackgroundColour(m_color_bg_normal);

    // Without this, stretch spacers and edges may show white pixels in dark mode
    Bind(wxEVT_ERASE_BACKGROUND,
         [this](wxEraseEvent &event)
         {
             wxDC *dc = event.GetDC();
             if (dc)
             {
                 wxSize size = GetClientSize();
                 dc->SetBrush(wxBrush(GetBackgroundColour()));
                 dc->SetPen(*wxTRANSPARENT_PEN);
                 dc->DrawRectangle(0, 0, size.x, size.y);
             }
         });

    // Fix for custom-painted buttons not repainting after window is obscured and uncovered
    // Bind to top-level window's activation event to refresh all buttons
    wxWindow *topLevel = wxGetTopLevelParent(this);
    if (topLevel)
    {
        topLevel->Bind(wxEVT_ACTIVATE,
                       [this](wxActivateEvent &event)
                       {
                           event.Skip(); // Let other handlers process this too
                           if (event.GetActive())
                           {
                               // Window became active - refresh all custom-painted buttons
                               for (const auto &tab : m_tabs)
                               {
                                   tab.button->Refresh();
                               }
                               if (m_slice_button)
                                   m_slice_button->Refresh();
                               if (m_printer_webview_btn)
                                   m_printer_webview_btn->Refresh();
                               if (m_print_settings_btn)
                                   m_print_settings_btn->Refresh();
                               if (m_filament_settings_btn)
                                   m_filament_settings_btn->Refresh();
                               if (m_printer_settings_btn)
                                   m_printer_settings_btn->Refresh();
                               if (m_search_btn)
                                   m_search_btn->Refresh();
                               if (m_settings_dropdown_btn)
                                   m_settings_dropdown_btn->Refresh();
                           }
                       });
    }

    auto *sizer = new wxBoxSizer(wxHORIZONTAL);
    sizer->AddSpacer(GetScaledMargin()); // Left margin (scaled)

    SetSizer(sizer);

    // Responsive layout: toggle between expanded (3 buttons) and collapsed (dropdown) settings
    Bind(wxEVT_SIZE,
         [this](wxSizeEvent &event)
         {
             event.Skip();
             UpdateSettingsLayout();
         });

    // The timers deliver to themselves; both are stopped in the destructor
    m_export_menu_hover_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { OnExportMenuHoverTimer(); });
#ifndef __WXGTK__
    m_export_menu_watch_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent &) { OnExportMenuWatchTimer(); });
#endif

    // Bound once on the top-level window and unbound in the destructor
    if (wxWindow *top = wxGetTopLevelParent(this))
    {
        m_char_hook_window = top;
        top->Bind(wxEVT_CHAR_HOOK, &ModernTabBar::OnTopLevelCharHook, this);
    }
}

ModernTabBar::~ModernTabBar()
{
    // No tick may run on a tab bar being destroyed. The menu is not touched: it owns itself and is released by
    // its own dismissal or by the menu cleanup at shutdown.
    m_export_menu_hover_timer.Stop();
    StopExportMenuWatch();
    m_export_menu.reset();
    m_export_menu_shown.reset();
    // The weak reference is null when the top-level window went first
    if (wxWindow *top = m_char_hook_window.get())
        top->Unbind(wxEVT_CHAR_HOOK, &ModernTabBar::OnTopLevelCharHook, this);
}

// Escape (with no modifier or with Shift only) with an export menu open closes it and is consumed, so it reaches
// neither the 3D view nor anything else. Every other key, and Escape with no export menu open (one the popup already
// closed itself included), goes on.
void ModernTabBar::OnTopLevelCharHook(wxKeyEvent &evt)
{
    const std::shared_ptr<CustomMenu> menu = m_export_menu_shown.lock();
    if (evt.GetKeyCode() != WXK_ESCAPE || (evt.GetModifiers() & ~wxMOD_SHIFT) != wxMOD_NONE || menu == nullptr ||
        !menu->IsShown())
    {
        evt.Skip();
        return;
    }
    menu->DismissWithNotify();
    m_export_menu_shown.reset();
    // A watched menu ends its watch now: the hover stays disarmed while the pointer rests on the button
    if (m_export_menu.lock() == menu)
        FinishExportMenuWatch();
}

void ModernTabBar::AddButton(TabType type, const wxString &label, std::function<void()> callback)
{
    auto *button = CreateStyledButton(label);

    button->Bind(wxEVT_LEFT_UP, [this, type](wxMouseEvent &) { OnButtonClick(type); });
    button->Bind(wxEVT_ENTER_WINDOW,
                 [button, this](wxMouseEvent &)
                 {
                     if (!button->IsEnabled())
                         return;
                     button->SetBackgroundColour(m_color_bg_hover);
                     button->Refresh();
                 });
    button->Bind(wxEVT_LEAVE_WINDOW,
                 [button, this, type](wxMouseEvent &)
                 {
                     if (!button->IsEnabled())
                         return;
                     button->SetBackgroundColour(IsSelected(type) ? m_color_bg_selected : m_color_bg_normal);
                     button->Refresh();
                 });

    GetSizer()->Add(button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, GetScaledSmallMargin());

    m_tabs.push_back({button, type, callback, true});

    // Select first tab by default
    if (m_tabs.size() == 1)
    {
        SelectTab(type);
    }
}

void ModernTabBar::AddSettingsDropdownButton(std::function<void(TabType)> callback)
{
    m_settings_callback = callback;

    // Helper lambda: common click logic for selecting a settings tab
    auto select_settings_tab = [this](TabType selected_type)
    {
        if (!m_settings_callback)
            return;

        // If leaving the printer webview tab, hide its content first
        if (m_selected_tab == TAB_PRINTER_WEBVIEW && m_printer_webview_btn)
        {
            if (auto *mainframe = dynamic_cast<MainFrame *>(wxGetApp().GetTopWindow()))
            {
                mainframe->hide_printer_webview_content();
            }
            m_printer_webview_btn->Refresh();
        }

        m_selected_tab = selected_type;
        UpdateButtonStyles();
        UpdateSliceButtonVisibility();
        m_settings_callback(selected_type);
    };

    // --- Create 3 individual settings buttons (shown when expanded) ---

    auto create_individual_settings_btn = [this, select_settings_tab](const wxString &label, TabType type) -> wxPanel *
    {
        wxPanel *btn = CreateStyledButton(label);

        btn->Bind(wxEVT_LEFT_UP, [select_settings_tab, type](wxMouseEvent &) { select_settings_tab(type); });
        btn->Bind(wxEVT_ENTER_WINDOW,
                  [btn, this](wxMouseEvent &)
                  {
                      btn->SetBackgroundColour(m_color_bg_hover);
                      btn->Refresh();
                  });
        btn->Bind(wxEVT_LEAVE_WINDOW,
                  [btn, this, type](wxMouseEvent &)
                  {
                      btn->SetBackgroundColour((m_selected_tab == type) ? m_color_bg_selected : m_color_bg_normal);
                      btn->Refresh();
                  });

        // Initially hidden - UpdateSettingsLayout() will show them if there's enough space
        btn->Hide();
        GetSizer()->Add(btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, GetScaledSmallMargin());
        return btn;
    };

    m_print_settings_btn = create_individual_settings_btn(_L("Print Settings"), TAB_PRINT_SETTINGS);
    m_filament_settings_btn = create_individual_settings_btn(_L("Filament Settings"), TAB_FILAMENTS);
    m_printer_settings_btn = create_individual_settings_btn(_L("Printer Settings"), TAB_PRINTERS);

    // --- Search action button (always visible with expanded settings) ---
    {
        m_search_btn = CreateStyledButton(_L("Search Settings"));

        m_search_btn->Bind(wxEVT_LEFT_UP, [](wxMouseEvent &) { wxGetApp().show_search_dialog(); });
        m_search_btn->Bind(wxEVT_ENTER_WINDOW,
                           [this](wxMouseEvent &)
                           {
                               m_search_btn->SetBackgroundColour(m_color_bg_hover);
                               m_search_btn->Refresh();
                           });
        m_search_btn->Bind(wxEVT_LEAVE_WINDOW,
                           [this](wxMouseEvent &)
                           {
                               m_search_btn->SetBackgroundColour(m_color_bg_normal);
                               m_search_btn->Refresh();
                           });

        m_search_btn->Hide();
        GetSizer()->Add(m_search_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, GetScaledSmallMargin());
    }

    // --- Create collapsed Settings dropdown button (shown when not enough space) ---

    m_settings_dropdown_btn = new wxPanel(this, wxID_ANY, wxDefaultPosition, GetScaledButtonSize(), wxBORDER_NONE);
    m_settings_dropdown_btn->SetLabel(_L("Settings"));
    m_settings_dropdown_btn->SetBackgroundColour(m_color_bg_normal);
    m_settings_dropdown_btn->SetForegroundColour(m_color_text_normal);
    m_settings_dropdown_btn->SetBackgroundStyle(wxBG_STYLE_PAINT);

    // Custom paint handler for Settings button with border when active
    m_settings_dropdown_btn->Bind(wxEVT_PAINT,
                                  [this](wxPaintEvent &)
                                  {
                                      wxAutoBufferedPaintDC dc(m_settings_dropdown_btn);
                                      wxSize size = m_settings_dropdown_btn->GetSize();

                                      bool is_active = (m_selected_tab == TAB_PRINT_SETTINGS ||
                                                        m_selected_tab == TAB_FILAMENTS ||
                                                        m_selected_tab == TAB_PRINTERS);

                                      const int corner_radius = GetScaledCornerRadius();

                                      // Fill entire area with parent background color
                                      dc.SetPen(*wxTRANSPARENT_PEN);
                                      dc.SetBrush(wxBrush(GetBackgroundColour()));
                                      dc.DrawRectangle(0, 0, size.x, size.y);

                                      // Draw the rounded button background
                                      dc.SetBrush(wxBrush(m_settings_dropdown_btn->GetBackgroundColour()));
                                      dc.SetPen(*wxTRANSPARENT_PEN);
                                      dc.DrawRoundedRectangle(0, 0, size.x, size.y, corner_radius);

                                      // Draw rounded border for active state
                                      if (is_active)
                                      {
                                          wxColour brand_color = UIColors::AccentPrimary(); // themed accent
                                          dc.SetPen(wxPen(brand_color, 1));
                                          dc.SetBrush(*wxTRANSPARENT_BRUSH);
                                          dc.DrawRoundedRectangle(0, 0, size.x - 1, size.y - 1, corner_radius);
                                      }

                                      // Draw text (with ellipsis if it overflows)
                                      dc.SetTextForeground(m_settings_dropdown_btn->GetForegroundColour());
                                      dc.SetFont(m_settings_dropdown_btn->GetFont());

                                      wxString display_text = m_settings_dropdown_btn->GetLabel();
                                      wxCoord textWidth, textHeight;
                                      dc.GetTextExtent(display_text, &textWidth, &textHeight);

                                      int available_width = size.x - 2 * GetScaledHMargin();
                                      if (textWidth > available_width)
                                          display_text = wxControl::Ellipsize(display_text, dc, wxELLIPSIZE_END,
                                                                              available_width);
                                      dc.GetTextExtent(display_text, &textWidth, &textHeight);

                                      int x = (size.x - textWidth) / 2;
                                      int y = (size.y - textHeight) / 2;
                                      dc.DrawText(display_text, x, y);
                                  });

    m_settings_dropdown_btn->Bind(
        wxEVT_LEFT_UP,
        [this, select_settings_tab](wxMouseEvent &)
        {
            wxMenu menu;
            wxMenuItem *print_item = menu.Append(static_cast<int>(TAB_PRINT_SETTINGS), _L("Print Settings"));
            set_menu_item_bitmap(print_item, "cog");
            wxMenuItem *filament_item = menu.Append(static_cast<int>(TAB_FILAMENTS), _L("Filament Settings"));
            set_menu_item_bitmap(filament_item, "spool");
            wxMenuItem *printer_item = menu.Append(static_cast<int>(TAB_PRINTERS), _L("Printer Settings"));
            set_menu_item_bitmap(printer_item, "printer");
            menu.AppendSeparator();
            // Use wxID_HIGHEST+1 to avoid collision with TabType enum values
            const int search_menu_id = wxID_HIGHEST + 1;
            wxMenuItem *search_item = menu.Append(search_menu_id, _L("Search Settings"));
            set_menu_item_bitmap(search_item, "search");

            // Position menu at bottom-left of button (like standard menu bar menus)
            wxPoint menu_pos(0, m_settings_dropdown_btn->GetSize().y);

            // Use CustomMenu for consistent theming
            auto customMenu = CustomMenu::FromWxMenu(&menu, m_settings_dropdown_btn);
            if (customMenu)
            {
                customMenu->SetCallback(static_cast<int>(TAB_PRINT_SETTINGS),
                                        [select_settings_tab]() { select_settings_tab(TAB_PRINT_SETTINGS); });
                customMenu->SetCallback(static_cast<int>(TAB_FILAMENTS),
                                        [select_settings_tab]() { select_settings_tab(TAB_FILAMENTS); });
                customMenu->SetCallback(static_cast<int>(TAB_PRINTERS),
                                        [select_settings_tab]() { select_settings_tab(TAB_PRINTERS); });
                customMenu->SetCallback(search_menu_id, []() { wxGetApp().show_search_dialog(); });

                customMenu->KeepAliveUntilDismissed(customMenu);
                if (!customMenu->GetParent())
                    customMenu->Create(m_settings_dropdown_btn);
                wxPoint screenPos = m_settings_dropdown_btn->ClientToScreen(menu_pos);
                customMenu->ShowAt(screenPos, m_settings_dropdown_btn);
            }
            else
            {
                // Fallback to native menu
                int selection = m_settings_dropdown_btn->GetPopupMenuSelectionFromUser(menu, menu_pos);
                if (selection == search_menu_id)
                    wxGetApp().show_search_dialog();
                else if (selection != wxID_NONE)
                    select_settings_tab(static_cast<TabType>(selection));
            }
        });

    m_settings_dropdown_btn->Bind(wxEVT_ENTER_WINDOW,
                                  [this](wxMouseEvent &)
                                  {
                                      m_settings_dropdown_btn->SetBackgroundColour(m_color_bg_hover);
                                      m_settings_dropdown_btn->Refresh();
                                  });
    m_settings_dropdown_btn->Bind(wxEVT_LEAVE_WINDOW,
                                  [this](wxMouseEvent &)
                                  {
                                      bool is_settings_selected = (m_selected_tab == TAB_PRINT_SETTINGS ||
                                                                   m_selected_tab == TAB_FILAMENTS ||
                                                                   m_selected_tab == TAB_PRINTERS);
                                      m_settings_dropdown_btn->SetBackgroundColour(
                                          is_settings_selected ? m_color_bg_selected : m_color_bg_normal);
                                      m_settings_dropdown_btn->Refresh();
                                  });

    GetSizer()->Add(m_settings_dropdown_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, GetScaledSmallMargin());
}

void ModernTabBar::UpdateSettingsLayout(bool force)
{
    // Nothing to do if individual buttons weren't created yet
    if (!m_print_settings_btn || !m_settings_dropdown_btn)
        return;

    const int margin = GetScaledSmallMargin();
    const int left_margin = GetScaledMargin();

    int fixed_width = left_margin; // Left spacer

    // Tab buttons (Prepare, Preview) - use actual MinSize widths
    for (const auto &tab : m_tabs)
        fixed_width += tab.button->GetMinSize().GetWidth() + margin;

    // Printer webview button (if present)
    if (m_printer_webview_btn && m_printer_webview_btn->IsShown())
        fixed_width += m_printer_webview_btn->GetMinSize().GetWidth() + margin;

    // Slice button + its right margin
    if (m_slice_button && m_slice_button->IsShown())
        fixed_width += GetScaledSliceButtonWidth() + GetScaledMargin();

    // Calculate width for expanded mode (sum of actual settings button widths)
    int expanded_settings_width = 0;
    for (wxPanel *btn : {m_print_settings_btn, m_filament_settings_btn, m_printer_settings_btn, m_search_btn})
    {
        if (btn)
            expanded_settings_width += btn->GetMinSize().GetWidth() + margin;
    }

    int total_expanded = fixed_width + expanded_settings_width;

    // Current available width
    int available_width = GetSize().GetWidth();

    bool should_expand = (available_width >= total_expanded);

    if (!force && should_expand == m_settings_expanded)
        return; // No change needed

    m_settings_expanded = should_expand;

    if (m_settings_expanded)
    {
        // Show individual buttons, hide dropdown
        m_print_settings_btn->Show();
        m_filament_settings_btn->Show();
        m_printer_settings_btn->Show();
        if (m_search_btn)
            m_search_btn->Show();
        m_settings_dropdown_btn->Hide();
    }
    else
    {
        // Hide individual buttons, show dropdown
        m_print_settings_btn->Hide();
        m_filament_settings_btn->Hide();
        m_printer_settings_btn->Hide();
        if (m_search_btn)
            m_search_btn->Hide();
        m_settings_dropdown_btn->Show();
    }

    Layout();
    Refresh();
}

void ModernTabBar::SelectTab(TabType type)
{
    if (type == m_selected_tab)
        return;

    // If leaving the printer webview tab, hide its content first
    if (m_selected_tab == TAB_PRINTER_WEBVIEW && m_printer_webview_btn)
    {
        // Notify MainFrame to hide the webview content
        if (auto *mainframe = dynamic_cast<MainFrame *>(wxGetApp().GetTopWindow()))
        {
            mainframe->hide_printer_webview_content();
        }
        m_printer_webview_btn->Refresh();
    }

    // Settings tabs (Print/Filament/Printer) are not in m_tabs; they are handled
    // via m_settings_callback from AddSettingsDropdownButton.
    if (m_settings_callback && (type == TAB_PRINT_SETTINGS || type == TAB_FILAMENTS || type == TAB_PRINTERS))
    {
        m_selected_tab = type;
        UpdateButtonStyles();
        UpdateSliceButtonVisibility();
        m_settings_callback(type);
        return;
    }

    // Find and execute callback for regular tabs (Prepare, Preview, etc.)
    for (auto &tab : m_tabs)
    {
        if (tab.type == type && tab.enabled)
        {
            m_selected_tab = type;
            if (tab.callback)
            {
                tab.callback();
            }
            UpdateButtonStyles();
            UpdateSliceButtonVisibility();
            break;
        }
    }
}

void ModernTabBar::EnableTab(TabType type, bool enable)
{
    for (auto &tab : m_tabs)
    {
        if (tab.type == type)
        {
            tab.enabled = enable;
            tab.button->Enable(enable);
            if (!enable)
            {
                // Use centralized disabled colors from UIColors
                tab.button->SetBackgroundColour(UIColors::TabBackgroundDisabled());
                tab.button->SetForegroundColour(m_color_text_disabled);
            }
            else
            {
                UpdateButtonStyles();
            }
            tab.button->Refresh();
            break;
        }
    }
}

void ModernTabBar::OnButtonClick(TabType type)
{
    SelectTab(type);
}

void ModernTabBar::UpdateButtonStyles()
{
    for (const auto &tab : m_tabs)
    {
        // Check if tab is disabled first
        if (!tab.enabled)
        {
            // Use centralized disabled colors from UIColors
            tab.button->SetBackgroundColour(UIColors::TabBackgroundDisabled());
            tab.button->SetForegroundColour(m_color_text_disabled);
        }
        else if (tab.type == m_selected_tab)
        {
            tab.button->SetBackgroundColour(m_color_bg_normal); // Same as unselected
            tab.button->SetForegroundColour(m_color_text_selected);
            tab.button->SetFont(tab.button->GetFont().GetBaseFont());
        }
        else
        {
            tab.button->SetBackgroundColour(m_color_bg_normal);
            tab.button->SetForegroundColour(m_color_text_normal);
            tab.button->SetFont(tab.button->GetFont().GetBaseFont());
        }
        tab.button->Refresh();
    }

    // Also update printer webview button if it exists
    if (m_printer_webview_btn)
    {
        m_printer_webview_btn->SetBackgroundColour((m_selected_tab == TAB_PRINTER_WEBVIEW) ? m_color_bg_selected
                                                                                           : m_color_bg_normal);
        m_printer_webview_btn->Refresh();
    }

    // Update Settings dropdown button if it exists
    if (m_settings_dropdown_btn)
    {
        bool is_settings_selected = (m_selected_tab == TAB_PRINT_SETTINGS || m_selected_tab == TAB_FILAMENTS ||
                                     m_selected_tab == TAB_PRINTERS);
        m_settings_dropdown_btn->SetBackgroundColour(is_settings_selected ? m_color_bg_selected : m_color_bg_normal);
        m_settings_dropdown_btn->SetForegroundColour(is_settings_selected ? m_color_text_selected
                                                                          : m_color_text_normal);
        m_settings_dropdown_btn->Refresh();
    }

    // Update individual settings buttons if they exist
    auto update_settings_btn = [this](wxPanel *btn, TabType type)
    {
        if (!btn)
            return;
        bool is_selected = (m_selected_tab == type);
        btn->SetBackgroundColour(is_selected ? m_color_bg_normal : m_color_bg_normal);
        btn->SetForegroundColour(is_selected ? m_color_text_selected : m_color_text_normal);
        btn->Refresh();
    };
    update_settings_btn(m_print_settings_btn, TAB_PRINT_SETTINGS);
    update_settings_btn(m_filament_settings_btn, TAB_FILAMENTS);
    update_settings_btn(m_printer_settings_btn, TAB_PRINTERS);

    // Search button is an action button, never selected
    if (m_search_btn)
    {
        m_search_btn->SetBackgroundColour(m_color_bg_normal);
        m_search_btn->SetForegroundColour(m_color_text_normal);
        m_search_btn->Refresh();
    }
}

wxPanel *ModernTabBar::CreateStyledButton(const wxString &label)
{
    // A wxPanel rather than a wxButton: wxButton on GTK3 has native theme rendering that cannot
    // be fully suppressed, which makes the custom-drawn buttons inconsistent. wxPanel with
    // wxBG_STYLE_PAINT gives a clean canvas on all platforms.
    int btn_w = GetButtonWidthForLabel(label);
    wxSize btn_size(btn_w, GetScaledButtonHeight());
    auto *button = new wxPanel(this, wxID_ANY, wxDefaultPosition, btn_size, wxBORDER_NONE);
    button->SetMinSize(btn_size);
    button->SetLabel(label);

    // Set modern styling
    button->SetBackgroundColour(m_color_bg_normal);
    button->SetForegroundColour(m_color_text_normal);
    button->SetBackgroundStyle(wxBG_STYLE_PAINT);

    // Create rounded corners effect with custom paint
    button->Bind(wxEVT_PAINT,
                 [button, this](wxPaintEvent &evt)
                 {
                     wxAutoBufferedPaintDC dc(button);

                     // Get button size
                     wxSize size = button->GetSize();
                     wxRect rect(0, 0, size.x, size.y);

                     bool is_active = false;
                     for (const auto &tab : m_tabs)
                     {
                         if (tab.button == button && tab.type == m_selected_tab)
                         {
                             is_active = true;
                             break;
                         }
                     }
                     // Also check individual settings buttons
                     if (!is_active)
                     {
                         if ((button == m_print_settings_btn && m_selected_tab == TAB_PRINT_SETTINGS) ||
                             (button == m_filament_settings_btn && m_selected_tab == TAB_FILAMENTS) ||
                             (button == m_printer_settings_btn && m_selected_tab == TAB_PRINTERS))
                         {
                             is_active = true;
                         }
                     }

                     const int corner_radius = GetScaledCornerRadius();

                     // First, fill entire area with parent background color to create corner cutouts
                     dc.SetPen(*wxTRANSPARENT_PEN);
                     dc.SetBrush(wxBrush(GetBackgroundColour()));
                     dc.DrawRectangle(0, 0, size.x, size.y);

                     // Then draw the rounded button background
                     dc.SetBrush(wxBrush(button->GetBackgroundColour()));
                     dc.SetPen(*wxTRANSPARENT_PEN);
                     dc.DrawRoundedRectangle(0, 0, size.x, size.y, corner_radius);

                     // Draw rounded border for active tab
                     if (is_active)
                     {
                         wxColour brand_color = UIColors::AccentPrimary(); // themed accent
                         dc.SetPen(wxPen(brand_color, 1));
                         dc.SetBrush(*wxTRANSPARENT_BRUSH);
                         dc.DrawRoundedRectangle(0, 0, size.x - 1, size.y - 1, corner_radius);
                     }

                     // Draw text (with ellipsis if it overflows the button)
                     dc.SetTextForeground(button->GetForegroundColour());
                     dc.SetFont(button->GetFont());

                     wxString display_text = button->GetLabel();
                     wxCoord textWidth, textHeight;
                     dc.GetTextExtent(display_text, &textWidth, &textHeight);

                     int available_width = size.x - 2 * GetScaledHMargin();
                     if (textWidth > available_width)
                         display_text = wxControl::Ellipsize(display_text, dc, wxELLIPSIZE_END, available_width);
                     dc.GetTextExtent(display_text, &textWidth, &textHeight);

                     int x = (size.x - textWidth) / 2;
                     int y = (size.y - textHeight) / 2;
                     dc.DrawText(display_text, x, y);
                 });

    return button;
}

void ModernTabBar::UpdateColors()
{
    bool is_dark = wxGetApp().dark_mode();

    if (is_dark)
    {
        // Dark mode colors - preFlight warm tint (centralized in UIColors)
        m_color_bg_normal = UIColors::TabBackgroundNormalDark();
        m_color_bg_hover = UIColors::TabBackgroundHoverDark();
        m_color_bg_selected = UIColors::TabBackgroundSelectedDark();
        m_color_text_normal = UIColors::TabTextNormalDark();
        m_color_text_selected = UIColors::TabTextSelectedDark();
        m_color_text_disabled = UIColors::TabTextDisabledDark();
        m_color_border = UIColors::TabBorderDark();
    }
    else
    {
        // Light mode colors - preFlight warm tint (centralized in UIColors)
        m_color_bg_normal = UIColors::TabBackgroundNormalLight();
        m_color_bg_hover = UIColors::TabBackgroundHoverLight();
        m_color_bg_selected = UIColors::TabBackgroundSelectedLight();
        m_color_text_normal = UIColors::TabTextNormalLight();
        m_color_text_selected = UIColors::TabTextSelectedLight();
        m_color_text_disabled = UIColors::TabTextDisabledLight();
        m_color_border = UIColors::TabBorderLight();
    }

    // Update panel background
    SetBackgroundColour(m_color_bg_normal);
}

void ModernTabBar::sys_color_changed()
{
    // Update colors based on new theme
    UpdateColors();

    // Update all button styles
    UpdateButtonStyles();

    // Update slice button colors if it exists
    if (m_slice_button)
    {
        m_slice_button->Refresh();
    }

    // Update printer webview button colors if it exists
    if (m_printer_webview_btn)
    {
        m_printer_webview_btn->SetBackgroundColour((m_selected_tab == TAB_PRINTER_WEBVIEW) ? m_color_bg_selected
                                                                                           : m_color_bg_normal);
        m_printer_webview_btn->Refresh();
    }

    // Update Settings dropdown button colors if it exists
    if (m_settings_dropdown_btn)
    {
        m_settings_dropdown_btn->Refresh();
    }

    // Update individual settings button colors
    for (wxPanel *btn : {m_print_settings_btn, m_filament_settings_btn, m_printer_settings_btn, m_search_btn})
    {
        if (btn)
            btn->Refresh();
    }

    // Refresh the panel
    Refresh();
}

void ModernTabBar::msw_rescale()
{
    // Update panel height
    SetMinSize(wxSize(-1, GetScaledTabHeight()));

    // Update all tab buttons with text-dependent widths
    int btn_h = GetScaledButtonHeight();
    for (auto &tab : m_tabs)
    {
        int w = GetButtonWidthForLabel(tab.button->GetLabel());
        wxSize sz(w, btn_h);
        tab.button->SetMinSize(sz);
        tab.button->SetSize(sz);
    }

    // Update settings dropdown button (fixed width - "Settings" is always short)
    if (m_settings_dropdown_btn)
    {
        wxSize dropdown_sz(GetScaledButtonWidth(), btn_h);
        m_settings_dropdown_btn->SetMinSize(dropdown_sz);
        m_settings_dropdown_btn->SetSize(dropdown_sz);
    }

    // Update individual settings buttons with text-dependent widths
    for (wxPanel *btn : {m_print_settings_btn, m_filament_settings_btn, m_printer_settings_btn, m_search_btn})
    {
        if (btn)
        {
            int w = GetButtonWidthForLabel(btn->GetLabel());
            wxSize sz(w, btn_h);
            btn->SetMinSize(sz);
            btn->SetSize(sz);
        }
    }

    // Update slice button
    if (m_slice_button)
    {
        wxSize slice_size = GetScaledSliceButtonSize();
        m_slice_button->SetMinSize(slice_size);
        m_slice_button->SetSize(slice_size);
    }

    FitPrinterWebViewButton();

    // Refresh all buttons to trigger repaint with new scaled values
    for (auto &tab : m_tabs)
    {
        tab.button->Refresh();
    }
    if (m_settings_dropdown_btn)
        m_settings_dropdown_btn->Refresh();
    for (wxPanel *btn : {m_print_settings_btn, m_filament_settings_btn, m_printer_settings_btn, m_search_btn})
    {
        if (btn)
            btn->Refresh();
    }
    if (m_slice_button)
        m_slice_button->Refresh();
    if (m_printer_webview_btn)
        m_printer_webview_btn->Refresh();

    // Re-evaluate expanded/collapsed after rescale since button sizes changed
    UpdateSettingsLayout(true);
}

void ModernTabBar::AddSliceButton(std::function<void()> slice_callback, std::function<void()> export_callback)
{
    m_slice_callback = slice_callback;
    m_export_callback = export_callback;

    // Create a custom button that matches Orca Slicer style
    m_slice_button = new wxPanel(this, wxID_ANY, wxDefaultPosition, GetScaledSliceButtonSize(), wxBORDER_NONE);
    m_slice_button->SetMinSize(GetScaledSliceButtonSize());
    m_slice_button->SetBackgroundStyle(wxBG_STYLE_PAINT);

    // Bind paint event for custom drawing
    m_slice_button->Bind(wxEVT_PAINT,
                         [this](wxPaintEvent &event)
                         {
                             wxAutoBufferedPaintDC dc(m_slice_button);
                             wxSize size = m_slice_button->GetSize();

                             // The preferences are read here too, so a change made in Preferences shows at the
                             // next paint (the main frame repaints the button when it is activated again)
                             UpdateExportActions();
                             const bool show_dropdown = ShowsExportMenu();

                             // Colors
                             // Fully themed CTA - accent body, darker-accent dropdown zone + border, and the
                             // themed glyph color (accent_text) drawn on the accent.
                             wxColour body_bg = UIColors::AccentPrimary();    // themed accent (button body)
                             wxColour accent_dark = UIColors::AccentDark();   // darker accent (dropdown zone + border)
                             wxColour accent_hover = UIColors::AccentHover(); // themed accent hover (pressed dropdown)
                             wxColour text_color = UIColors::AccentText();    // themed glyph drawn on the accent
                             // Disabled colors use centralized UIColors (matching tab disabled style)
                             wxColour disabled_bg = UIColors::TabBackgroundDisabled();
                             wxColour disabled_text = UIColors::TabTextDisabled();
                             const int corner_radius = GetScaledSmallCornerRadius();
                             const int dropdown_width = show_dropdown ? GetScaledDropdownWidth()
                                                                      : 0; // Only show dropdown area if needed

                             // First, clear the entire button area with the parent background color
                             dc.SetBrush(wxBrush(GetBackgroundColour()));
                             dc.SetPen(*wxTRANSPARENT_PEN);
                             dc.DrawRectangle(0, 0, size.x, size.y);

                             // Choose colors based on enabled state
                             bool effectively_enabled = m_slice_button_enabled;
                             wxColour bg_color = effectively_enabled ? body_bg : disabled_bg;
                             wxColour border_color = effectively_enabled ? accent_dark : disabled_bg;
                             wxColour current_text_color = effectively_enabled ? text_color : disabled_text;

                             // Draw background with rounded corners (match border dimensions)
                             dc.SetBrush(wxBrush(bg_color));
                             dc.SetPen(*wxTRANSPARENT_PEN);
                             dc.DrawRoundedRectangle(0, 0, size.x - 1, size.y - 1, corner_radius);

                             // Draw the accent on the left (dropdown area) only if dropdown is shown
                             if (show_dropdown)
                             {
                                 wxColour accent_color = m_slice_button_pressed ? accent_hover : accent_dark;
                                 dc.SetBrush(wxBrush(accent_color));
                                 dc.SetPen(*wxTRANSPARENT_PEN);
                                 dc.DrawRoundedRectangle(1, 1, dropdown_width - 1, size.y - 2, corner_radius - 1);

                                 // Draw dropdown arrow (chevron) - all dimensions scaled for DPI
                                 const int chevron_pen = GetScaledChevronPenWidth();
                                 const int chevron_offset = GetScaledChevronOffset();
                                 const int chevron_size = GetScaledChevronArrowSize();
                                 dc.SetPen(wxPen(text_color, chevron_pen));
                                 int arrow_x = dropdown_width / 2;
                                 int arrow_y = size.y / 2 - chevron_offset;
                                 dc.DrawLine(arrow_x - chevron_size, arrow_y, arrow_x, arrow_y + chevron_size);
                                 dc.DrawLine(arrow_x, arrow_y + chevron_size, arrow_x + chevron_size, arrow_y);
                             }

                             // Draw thin border around entire button
                             dc.SetBrush(*wxTRANSPARENT_BRUSH);
                             dc.SetPen(wxPen(border_color, 1));
                             dc.DrawRoundedRectangle(0, 0, size.x - 1, size.y - 1, corner_radius);

                             // Draw text
                             dc.SetTextForeground(current_text_color);
                             dc.SetFont(GetFont());
                             wxString label = SliceButtonLabel();
                             wxSize text_size = dc.GetTextExtent(label);
                             // Center text - if dropdown shown, offset by dropdown width; otherwise center in full button
                             int text_x = show_dropdown ? (dropdown_width + (size.x - dropdown_width - text_size.x) / 2)
                                                        : ((size.x - text_size.x) / 2);
                             int text_y = (size.y - text_size.y) / 2;
                             dc.DrawText(label, text_x, text_y);
                         });

    // Handle mouse events
    m_slice_button->Bind(wxEVT_LEFT_DOWN,
                         [this](wxMouseEvent &event)
                         {
                             m_slice_button_press_stamp = event.GetTimestamp();
                             // A press that closed this button's menu, finds it open or falls in a hover-opened
                             // menu's click grace does nothing more
                             if (SlicePressTogglesExportMenu(event))
                                 return;

                             if (!m_slice_button_enabled)
                                 return;

                             // A click opens no menu on hover until the pointer has left the button
                             m_export_menu_hover_timer.Stop();
                             m_export_menu_hover_armed = false;

                             // A press while this button's watched menu is open does nothing here: the menu either
                             // ignored it (a hover-opened menu within its click grace) and stays open, or closed on
                             // it. No second menu opens and the button is not drawn pressed.
                             if (ExportMenuWatchRunning())
                                 return;

                             m_slice_button_pressed = true;
                             m_slice_button->Refresh();

                             // The click acts on the actions as they are now (a preference may have changed)
                             UpdateExportActions();
                             if (ShowsExportMenu())
                             {
                                 // Two or more actions - show the menu anywhere on the button
                                 ShowExportMenu(false);
                             }
                             else
                             {
                                 // One action runs at once; before slicing the button slices
                                 std::function<void()> cb;
                                 if (!m_export_actions.empty())
                                     cb = ExportActionCallback(m_export_actions.front());
                                 if (!cb)
                                     cb = m_slice_callback;
#ifdef __APPLE__
                                 // Defer the callback to after the mouse event completes.
                                 // Running heavy operations (view switch + reslice) directly from
                                 // LEFT_DOWN confuses the macOS Cocoa event sequence and can trigger
                                 // spurious window close events.
                                 if (cb)
                                     wxTheApp->CallAfter([cb]() { cb(); });
#else
                                 if (cb)
                                     cb();
#endif
                             }
                         });

    // The second press of a double-click arrives as a double-click instead of a press. It toggles the button's menu
    // closed as a press does, and never opens a menu or runs an action a second time.
    m_slice_button->Bind(wxEVT_LEFT_DCLICK,
                         [this](wxMouseEvent &event)
                         {
                             // wxGTK can send one physical press both as a press and as a double-click, with the
                             // same time stamp; the press already acted
                             const long stamp = event.GetTimestamp();
                             if (stamp != 0 && stamp == m_slice_button_press_stamp)
                             {
                                 DBG_COUNT_LOAD("GUI_EXPORT_BUTTON_DUPLICATE_PRESS_IGNORED");
                                 return;
                             }
                             m_slice_button_press_stamp = stamp;
                             SlicePressTogglesExportMenu(event);
                         });

    m_slice_button->Bind(wxEVT_LEFT_UP,
                         [this](wxMouseEvent &event)
                         {
                             m_slice_button_pressed = false;
                             m_slice_button->Refresh();
                         });

    m_slice_button->Bind(wxEVT_ENTER_WINDOW,
                         [this](wxMouseEvent &event)
                         {
                             if (UpdateExportActions())
                                 m_slice_button->Refresh();
                             UpdateSliceButtonToolTip();
                             StartExportMenuHover();
                         });

    // Motion starts the hover too, for a pointer already on the button when the menu became available or whose
    // enter event a pointer grab swallowed
    m_slice_button->Bind(wxEVT_MOTION,
                         [this](wxMouseEvent &event)
                         {
                             event.Skip();
                             StartExportMenuHover();
                         });

    m_slice_button->Bind(wxEVT_LEAVE_WINDOW,
                         [this](wxMouseEvent &event)
                         {
                             m_slice_button_pressed = false;
                             m_slice_button->Refresh();
                             m_export_menu_hover_timer.Stop();
#ifdef __WXGTK__
                             // Leaving toward an open menu does not count; that menu's watch rearms on close. Nor does
                             // the leave a menu's pointer grab, taken or ended, sends the button while the pointer
                             // stays on it: the hover would reopen a menu a press just closed.
                             if (!ExportMenuWatchRunning() && !PointerOnSliceButton())
                                 m_export_menu_hover_armed = true;
#else
                             // Leaving toward an open menu does not count; that menu's watch rearms on close
                             if (!ExportMenuWatchRunning())
                                 m_export_menu_hover_armed = true;
#endif
                         });

    // Add stretch spacer to push button to the right
    GetSizer()->AddStretchSpacer(1);

    // Add the button aligned to the right
    GetSizer()->Add(m_slice_button, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, GetScaledMargin());
}

// Builds and shows the export menu below the slice button; the click and the hover both open it here
void ModernTabBar::ShowExportMenu(bool opened_by_hover)
{
    if (!m_slice_button)
        return;

    // The menu lists the button's actions, in their order; each item's id is wxID_HIGHEST + 1 + its action
    const auto action_id = [](ExportAction action)
    {
        return wxID_HIGHEST + 1 + static_cast<int>(action);
    };
    const std::vector<ExportAction> actions = m_export_actions;
    wxMenu menu;
    for (const ExportAction action : actions)
    {
        const wxString label = action == ExportAction::SaveLocally ? _L("Save locally") : ExportActionLabel(action);
        const char *icon = action == ExportAction::SaveLocally     ? "save"
                           : action == ExportAction::SendToPrinter ? "export_gcode"
                                                                   : "cog";
        wxMenuItem *item = menu.Append(action_id(action), label);
        set_menu_item_bitmap(item, icon);
    }

    // Show menu at button position using CustomMenu for theming
    wxPoint menu_pos = m_slice_button->GetPosition();
    menu_pos.y += m_slice_button->GetSize().y;
    auto customMenu = CustomMenu::FromWxMenu(&menu, this);
    if (customMenu)
    {
        for (const ExportAction action : actions)
        {
            customMenu->SetCallback(action_id(action),
                                    [this, action]()
                                    {
                                        if (std::function<void()> cb = ExportActionCallback(action))
                                            cb();
                                    });
        }
        // A hover-opened menu ignores a click on the button for the click grace, and takes no key but Escape, so
        // typing in a sidebar field goes on while the pointer rests on the button; a click-opened one does neither
        if (opened_by_hover)
        {
            customMenu->SetAnchor(m_slice_button, EXPORT_MENU_CLICK_GRACE_MS,
                                  []() { DBG_COUNT_LOAD("GUI_EXPORT_MENU_HOVER_CLICK_IGNORED"); });
            customMenu->SetKeysPassThrough(true);
        }
        else
        {
            // No grace: the button only learns whether a press on it closed the menu
            customMenu->SetAnchor(m_slice_button, 0);
        }
        customMenu->KeepAliveUntilDismissed(customMenu);
        if (!customMenu->GetParent())
            customMenu->Create(this);
        wxPoint screenPos = ClientToScreen(menu_pos);
        customMenu->ShowAt(screenPos, this);
        // Escape closes it through the menus' key filter, whichever way it opened; the top-level char hook closes
        // a shown export menu the filter did not
        if (customMenu->IsShown())
            m_export_menu_shown = customMenu;

        // With the preference on, the shown menu is watched: a hover-opened one closes when the pointer leaves
        // it and the button, and either kind rearms the hover once it has closed with the pointer off the button.
        // With the preference off, a click-opened menu is left exactly as it always was.
        if (customMenu->IsShown() && (opened_by_hover || ExportMenuOnHoverEnabled()))
        {
            m_export_menu = customMenu;
            m_export_menu_by_hover = opened_by_hover;
            m_export_menu_hover_armed = false;
            m_export_menu_pointer_outside = false;
            m_export_menu_hover_timer.Stop();
            StartExportMenuWatch();
        }
    }
    else
    {
        menu.Bind(wxEVT_MENU,
                  [this, actions, action_id](wxCommandEvent &evt)
                  {
                      for (const ExportAction action : actions)
                          if (evt.GetId() == action_id(action))
                          {
                              if (std::function<void()> cb = ExportActionCallback(action))
                                  cb();
                              break;
                          }
                  });
        PopupMenu(&menu, menu_pos);
    }
}

// Read at every hover start, so a change in Preferences needs no restart; a missing key is on
bool ModernTabBar::ExportMenuOnHoverEnabled() const
{
    const AppConfig *config = wxGetApp().app_config;
    if (config == nullptr)
        return false;
    return !config->has("export_menu_on_hover") || config->get_bool("export_menu_on_hover");
}

bool ModernTabBar::PointerOnSliceButton() const
{
    return m_slice_button != nullptr && m_slice_button->IsShownOnScreen() &&
           m_slice_button->GetScreenRect().Contains(wxGetMousePosition());
}

// Starts the hover delay when the menu is available, the hover is armed and no menu of this button is open
void ModernTabBar::StartExportMenuHover()
{
    if (m_slice_button == nullptr || !ShowsExportMenu() || !m_export_menu_hover_armed ||
        m_export_menu_hover_timer.IsRunning() || ExportMenuWatchRunning())
        return;
    if (!ExportMenuOnHoverEnabled())
        return;
    m_export_menu_hover_timer.StartOnce(EXPORT_MENU_HOVER_DELAY_MS);
}

// Why a hover may not open the menu now, or nullptr when it may
const char *ModernTabBar::ExportMenuHoverSuppressReason() const
{
    if (!m_slice_button_enabled)
        return "the button is disabled";
    if (!m_slice_button->IsShownOnScreen())
        return "the button is hidden";
    if (wxTheApp == nullptr || !wxTheApp->IsActive())
        return "the application is not active";
    for (wxWindowList::compatibility_iterator item = wxTopLevelWindows.GetFirst(); item; item = item->GetNext())
    {
        const wxDialog *dialog = wxDynamicCast(item->GetData(), wxDialog);
        if (dialog != nullptr && dialog->IsModal())
            return "a modal dialog is open";
    }
    if (AnyMouseButtonDown())
        return "a mouse button is held down";
    if (CustomMenu::IsActiveContextMenuShown())
        return "another menu is open";
    return nullptr;
}

void ModernTabBar::OnExportMenuHoverTimer()
{
    if (m_slice_button == nullptr)
        return;
    // A preference changed during the delay can leave one action: the button is then a plain button
    if (UpdateExportActions())
        m_slice_button->Refresh();
    if (!ShowsExportMenu() || !m_export_menu_hover_armed || ExportMenuWatchRunning())
        return;
    // The pointer left before the delay (checked here too: a pointer grab can swallow the leave event)
    if (!PointerOnSliceButton() || !ExportMenuOnHoverEnabled())
        return;

    if (const char *reason = ExportMenuHoverSuppressReason())
    {
        // One count per hover: the hover rearms only when the pointer leaves the button
        m_export_menu_hover_armed = false;
        DBG_COUNT_LOAD("GUI_EXPORT_MENU_HOVER_SUPPRESSED");
        BOOST_LOG_TRIVIAL(info) << "Export menu not opened on hover: " << reason;
        return;
    }

    DBG_COUNT_LOAD("GUI_EXPORT_MENU_HOVER_OPENED");
    ShowExportMenu(true);
}

// Each tick: a closed menu ends the watch; a hover-opened menu closes once the pointer has been outside both the
// button and the menu for the leave grace
void ModernTabBar::OnExportMenuWatchTimer()
{
    const std::shared_ptr<CustomMenu> menu = m_export_menu.lock();
    if (menu == nullptr || !menu->IsShown())
    {
        FinishExportMenuWatch();
        return;
    }
    if (!m_export_menu_by_hover)
        return;

    // A held button keeps the menu open: closing it would hand the release of a press in the menu to the window
    // under the pointer
    if (AnyMouseButtonDown() || PointerOnSliceButton() || menu->ContainsPoint(wxGetMousePosition()))
    {
        m_export_menu_pointer_outside = false;
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    if (!m_export_menu_pointer_outside)
    {
        m_export_menu_pointer_outside = true;
        m_export_menu_outside_since = now;
        return;
    }
    if (now - m_export_menu_outside_since < std::chrono::milliseconds(EXPORT_MENU_LEAVE_GRACE_MS))
        return;

    DBG_COUNT_LOAD("GUI_EXPORT_MENU_HOVER_CLOSED_ON_LEAVE");
    menu->DismissWithNotify();
    FinishExportMenuWatch();
}

// Ends the watch of a closed menu. The hover rearms only when the pointer is off the button, so a menu closed
// by a choice or a click while the pointer rests on the button does not reopen until it leaves and comes back.
void ModernTabBar::FinishExportMenuWatch()
{
    StopExportMenuWatch();
    m_export_menu.reset();
    m_export_menu_by_hover = false;
    m_export_menu_pointer_outside = false;
    m_export_menu_hover_armed = !PointerOnSliceButton();
}

void ModernTabBar::StartExportMenuWatch()
{
#ifdef __WXGTK__
    StopExportMenuWatch();
    m_export_menu_watch_source = g_timeout_add(EXPORT_MENU_WATCH_INTERVAL_MS, &ModernTabBar::ExportMenuWatchSource,
                                               this);
#else
    m_export_menu_watch_timer.Start(EXPORT_MENU_WATCH_INTERVAL_MS);
#endif
}

void ModernTabBar::StopExportMenuWatch()
{
#ifdef __WXGTK__
    // GLib allows a source to be removed from within its own callback, which then reads it as destroyed
    if (m_export_menu_watch_source != 0)
    {
        g_source_remove(m_export_menu_watch_source);
        m_export_menu_watch_source = 0;
    }
#else
    m_export_menu_watch_timer.Stop();
#endif
}

bool ModernTabBar::ExportMenuWatchRunning() const
{
#ifdef __WXGTK__
    return m_export_menu_watch_source != 0;
#else
    return m_export_menu_watch_timer.IsRunning();
#endif
}

#ifdef __WXGTK__
int ModernTabBar::ExportMenuWatchSource(void *bar)
{
    // The tick may stop this watch, or end the tab bar, whose destructor stops it: after the tick only the source
    // itself is read
    GSource *source = g_main_current_source();
    static_cast<ModernTabBar *>(bar)->OnExportMenuWatchTimer();
    return source != nullptr && !g_source_is_destroyed(source) ? G_SOURCE_CONTINUE : G_SOURCE_REMOVE;
}
#endif

// A press on the slice button (its plain press or a double-click's second press) and this button's menu: true when
// the press belongs to the menu and the button does nothing more with it. A press that closed the menu on its way to
// the button, or that finds a click-opened menu still open (a second press within the menu's show grace), leaves it
// closed and opens nothing, so a second click toggles the menu whatever its timing. A hover-opened menu within its
// click grace stays open.
bool ModernTabBar::SlicePressTogglesExportMenu(const wxMouseEvent &event)
{
    if (m_slice_button == nullptr)
        return false;
    bool toggled = CustomMenu::TakeAnchorPressClose(m_slice_button);
    const std::shared_ptr<CustomMenu> menu = m_export_menu_shown.lock();
    if (!toggled && menu != nullptr && menu->IsShown())
    {
        // The menu counted the ignored press when it saw it
        if (menu->IsAnchorPressInGrace(m_slice_button->ClientToScreen(event.GetPosition())))
            return true;
        const bool watched = m_export_menu.lock() == menu;
        menu->DismissWithNotify();
        m_export_menu_shown.reset();
        // The close just recorded is this press's own
        CustomMenu::TakeAnchorPressClose(m_slice_button);
        if (watched)
            FinishExportMenuWatch();
        toggled = true;
    }
    if (!toggled)
        return false;
    // As after any click, the hover opens nothing until the pointer has left the button
    m_export_menu_hover_timer.Stop();
    m_export_menu_hover_armed = false;
    DBG_COUNT_LOAD("GUI_EXPORT_MENU_TOGGLED_CLOSED");
    return true;
}

// Read when needed, so a change in Preferences needs no restart; Save locally is offered unless the one-click
// preference is on
bool ModernTabBar::ExportButtonSaveLocallyEnabled() const
{
    const AppConfig *config = wxGetApp().app_config;
    if (config == nullptr)
        return true;
    return !config->get_bool("export_button_one_click");
}

// Nothing before slicing. Save locally is left out only when the preference drops it and another action is
// available, so a sliced plate always has at least one action.
std::vector<ModernTabBar::ExportAction> ModernTabBar::ExportActions() const
{
    std::vector<ExportAction> actions;
    if (!m_has_sliced_object)
        return actions;
    const bool send = CanSendToPrinter();
    const bool script = m_show_export_script;
    if ((!send && !script) || ExportButtonSaveLocallyEnabled())
        actions.push_back(ExportAction::SaveLocally);
    if (send)
        actions.push_back(ExportAction::SendToPrinter);
    if (script)
        actions.push_back(ExportAction::ExportToScript);
    return actions;
}

// Every input change and every read of the button (paint, enter, click, hover) comes through here
bool ModernTabBar::UpdateExportActions()
{
    std::vector<ExportAction> actions = ExportActions();
    bool changed = actions != m_export_actions;
    if (changed)
    {
        m_export_actions = std::move(actions);
        if (!m_export_actions.empty() && m_export_actions.front() != ExportAction::SaveLocally)
        {
            DBG_COUNT_LOAD("GUI_EXPORT_BUTTON_SAVE_LOCALLY_HIDDEN");
            BOOST_LOG_TRIVIAL(info) << "Export button: Save locally left out, " << m_export_actions.size()
                                    << " action(s) offered";
        }
    }
    if (m_slice_button != nullptr)
    {
        const wxString label = SliceButtonLabel();
        if (m_slice_button->GetLabel() != label)
        {
            m_slice_button->SetLabel(label);
            changed = true;
        }
        // A pointer resting on the button sees the new tooltip without leaving it
        if (changed)
            UpdateSliceButtonToolTip();
    }
    return changed;
}

wxString ModernTabBar::SliceButtonToolTip() const
{
    if (!m_slice_button_enabled)
    {
        // The disabled button says why, in this order: an open calibration test that cannot slice, an empty bed, any
        // other status the active bed cannot slice. A test's reasons are in its error notifications, so the tooltip
        // does not repeat them.
        const Plater *plater = wxGetApp().plater();
        const PrintStatus status = s_print_statuses[s_multiple_beds.get_active_bed()];
        if (plater != nullptr && ((plater->is_calibration_open() && !plater->calibration_notice().empty()) ||
                                  (status != PrintStatus::empty && !is_sliceable(status))))
            return _L("This plate cannot be sliced. See the notification for the reason.");
        return _L("Add objects to the platter to enable slicing");
    }
    // The menu opens under the pointer, where the tooltip would cover its items
    if (ShowsExportMenu() && ExportMenuOnHoverEnabled())
        return wxString();
    return m_has_sliced_object ? SliceButtonLabel() : _L("Slice the plate");
}

wxString ModernTabBar::SliceButtonHeldToolTip() const
{
    // What the last setter left on the control, read with no pointer over it
    return m_slice_button != nullptr ? m_slice_button->GetToolTipText() : wxString();
}

void ModernTabBar::UpdateSliceButtonToolTip()
{
    if (m_slice_button == nullptr)
        return;
    // The text is SliceButtonToolTip's; an empty one unsets the tooltip
    const wxString tooltip = SliceButtonToolTip();
    if (tooltip.IsEmpty())
        m_slice_button->UnsetToolTip();
    else
        m_slice_button->SetToolTip(tooltip);
}

wxString ModernTabBar::SliceButtonLabel() const
{
    if (!m_has_sliced_object)
        return _L("Slice Platter");
    if (m_export_actions.size() == 1)
        return ExportActionLabel(m_export_actions.front());
    return _L("Export G-code");
}

// The button's label for a single action; Save locally keeps the button's own "Export G-code"
wxString ModernTabBar::ExportActionLabel(ExportAction action)
{
    switch (action)
    {
    case ExportAction::SendToPrinter:
        return _L("Send to printer");
    case ExportAction::ExportToScript:
        return _L("Export to Script");
    case ExportAction::SaveLocally:
    default:
        return _L("Export G-code");
    }
}

std::function<void()> ModernTabBar::ExportActionCallback(ExportAction action) const
{
    switch (action)
    {
    case ExportAction::SendToPrinter:
        return m_send_to_printer_callback;
    case ExportAction::ExportToScript:
        return m_export_to_script_callback;
    case ExportAction::SaveLocally:
    default:
        return m_export_callback;
    }
}

void ModernTabBar::UpdateSliceButtonState(bool has_sliced_object)
{
    if (!m_slice_button)
        return;

    m_has_sliced_object = has_sliced_object;
    UpdateExportActions();

    // Update button visibility based on current tab
    UpdateSliceButtonVisibility();

    m_slice_button->Refresh();
}

void ModernTabBar::HideSliceButton()
{
    if (m_slice_button)
    {
        m_slice_button->Hide();
    }
}

void ModernTabBar::ShowSliceButton()
{
    if (m_slice_button)
    {
        m_slice_button->Show();
    }
}

void ModernTabBar::UpdateSliceButtonVisibility()
{
    if (!m_slice_button)
        return;

    m_slice_button->Show();
    m_slice_button->Refresh();
    Layout();
}

void ModernTabBar::EnableSliceButton(bool enable)
{
    if (!m_slice_button)
        return;

    // The tooltip follows the flag, so a pointer resting on the button reads the new one
    const bool changed = m_slice_button_enabled != enable;
    m_slice_button_enabled = enable;
    if (changed)
        UpdateSliceButtonToolTip();
    m_slice_button->Refresh();
}

bool ModernTabBar::IsPrinterConnected() const
{
    // Check if a physical printer with print_host is configured; the button's paint asks this too
    if (wxGetApp().preset_bundle == nullptr)
        return false;
    auto *selected_printer_config = wxGetApp().preset_bundle->physical_printers.get_selected_printer_config();
    if (!selected_printer_config)
        return false;

    const auto print_host_opt = selected_printer_config->option<ConfigOptionString>("print_host");
    return print_host_opt != nullptr && !print_host_opt->value.empty();
}

void ModernTabBar::SetSendToPrinterCallback(std::function<void()> callback)
{
    m_send_to_printer_callback = callback;
}

void ModernTabBar::SetExportToScriptCallback(std::function<void()> callback)
{
    m_export_to_script_callback = callback;
}

void ModernTabBar::RefreshExportScriptState()
{
    if (!m_slice_button)
        return;

    bool was_showing = m_show_export_script;
    m_show_export_script = false;

    const auto &config = wxGetApp().preset_bundle->prints.get_edited_preset().config;
    if (config.has("export_script_enabled") && config.opt_bool("export_script_enabled"))
    {
        auto *script_opt = config.option<ConfigOptionString>("export_script");
        if (script_opt && !script_opt->value.empty())
            m_show_export_script = true;
    }

    // Re-read the button's actions
    if (UpdateExportActions() || was_showing != m_show_export_script)
        m_slice_button->Refresh();
}

void ModernTabBar::RefreshPrinterConnectionState()
{
    if (!m_slice_button)
        return;

    // Re-read the button's actions for the current printer connection and export script; refresh on a change
    if (UpdateExportActions())
        m_slice_button->Refresh();
}

void ModernTabBar::ShowPrinterWebViewTab(const wxString &printerName, std::function<void()> callback)
{
    // Remove existing tab if any
    HidePrinterWebViewTab();

    m_printer_webview_name = printerName;
    m_printer_webview_callback = callback;

    // Create a custom panel for the printer webview tab with status indicator
    // Width matches regular tab buttons (scaled)
    m_printer_webview_btn = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE);
    m_printer_webview_btn->SetBackgroundStyle(wxBG_STYLE_PAINT);
    FitPrinterWebViewButton();

    // Set initial background color to match theme (important for proper initial rendering)
    m_printer_webview_btn->SetBackgroundColour(m_color_bg_normal);

    // Custom paint to draw status dot and label
    // Capture button pointer directly (like regular buttons) for stable reference during paint
    wxPanel *btn = m_printer_webview_btn;
    btn->Bind(wxEVT_PAINT,
              [btn, this](wxPaintEvent &evt)
              {
                  wxAutoBufferedPaintDC dc(btn);
                  wxSize size = btn->GetSize();

                  bool is_active = (m_selected_tab == TAB_PRINTER_WEBVIEW);
                  const int corner_radius = GetScaledCornerRadius();
                  const int dot_size = GetScaledDotSize();

                  // First, fill entire area with parent background color
                  dc.SetPen(*wxTRANSPARENT_PEN);
                  dc.SetBrush(wxBrush(GetBackgroundColour()));
                  dc.DrawRectangle(0, 0, size.x, size.y);

                  // Draw the rounded button background (use GetBackgroundColour for hover support)
                  dc.SetBrush(wxBrush(btn->GetBackgroundColour()));
                  dc.SetPen(*wxTRANSPARENT_PEN);
                  dc.DrawRoundedRectangle(0, 0, size.x, size.y, corner_radius);

                  // Draw rounded border for active tab
                  if (is_active)
                  {
                      wxColour brand_color = UIColors::AccentPrimary(); // themed accent
                      dc.SetPen(wxPen(brand_color, 1));
                      dc.SetBrush(*wxTRANSPARENT_BRUSH);
                      dc.DrawRoundedRectangle(0, 0, size.x - 1, size.y - 1, corner_radius);
                  }

                  // Draw status indicator dot
                  wxColour dot_color;
                  switch (m_connection_state)
                  {
                  case PrinterConnectionChecker::State::Online:
                      dot_color = wxColour(46, 184, 46); // Green
                      break;
                  case PrinterConnectionChecker::State::Offline:
                      dot_color = wxColour(220, 60, 60); // Red
                      break;
                  default:
                      dot_color = wxColour(128, 128, 128); // Gray
                      break;
                  }

                  // Draw text setup
                  dc.SetTextForeground(is_active ? m_color_text_selected : m_color_text_normal);
                  dc.SetFont(btn->GetFont());

                  wxCoord textWidth, textHeight;
                  dc.GetTextExtent(m_printer_webview_name, &textWidth, &textHeight);

                  // Calculate available width and truncate text if needed
                  const int dot_text_gap = GetScaledDotTextGap();
                  const int h_margin = GetScaledHMargin();
                  int max_content_width = size.x - 2 * h_margin;
                  int available_text_width = max_content_width - dot_size - dot_text_gap;

                  wxString display_text = m_printer_webview_name;
                  if (textWidth > available_text_width)
                  {
                      while (textWidth > available_text_width && display_text.length() > 3)
                      {
                          display_text = display_text.Left(display_text.length() - 4) + "...";
                          dc.GetTextExtent(display_text, &textWidth, &textHeight);
                      }
                  }

                  // Center the dot+text group horizontally
                  int content_width = dot_size + dot_text_gap + textWidth;
                  int content_x = (size.x - content_width) / 2;

                  // Draw status indicator dot (centered with text)
                  dc.SetBrush(wxBrush(dot_color));
                  dc.SetPen(*wxTRANSPARENT_PEN);
                  int dot_y = (size.y - dot_size) / 2;
                  dc.DrawEllipse(content_x, dot_y, dot_size, dot_size);

                  // Draw text (after dot)
                  int text_x = content_x + dot_size + dot_text_gap;
                  int text_y = (size.y - textHeight) / 2;
                  dc.DrawText(display_text, text_x, text_y);
              });

    // Handle click
    m_printer_webview_btn->Bind(wxEVT_LEFT_UP,
                                [this](wxMouseEvent &)
                                {
                                    m_selected_tab = TAB_PRINTER_WEBVIEW;
                                    UpdateButtonStyles();
                                    UpdateSliceButtonVisibility();
                                    if (m_printer_webview_callback)
                                    {
                                        m_printer_webview_callback();
                                    }
                                    m_printer_webview_btn->Refresh();
                                });

    // Handle hover
    m_printer_webview_btn->Bind(wxEVT_ENTER_WINDOW,
                                [this](wxMouseEvent &)
                                {
                                    m_printer_webview_btn->SetBackgroundColour(m_color_bg_hover);
                                    m_printer_webview_btn->Refresh();

                                    // Set tooltip based on connection state
                                    wxString tooltip;
                                    switch (m_connection_state)
                                    {
                                    case PrinterConnectionChecker::State::Online:
                                        tooltip = _L("Printer is online - Click to open web interface");
                                        break;
                                    case PrinterConnectionChecker::State::Offline:
                                        tooltip = _L("Printer is offline");
                                        break;
                                    default:
                                        tooltip = _L("Checking printer connection...");
                                        break;
                                    }
                                    m_printer_webview_btn->SetToolTip(tooltip);
                                });

    m_printer_webview_btn->Bind(wxEVT_LEAVE_WINDOW,
                                [this](wxMouseEvent &)
                                {
                                    m_printer_webview_btn->SetBackgroundColour((m_selected_tab == TAB_PRINTER_WEBVIEW)
                                                                                   ? m_color_bg_selected
                                                                                   : m_color_bg_normal);
                                    m_printer_webview_btn->Refresh();
                                });

    // Insert the button after Settings dropdown, before the stretch spacer
    wxSizer *sizer = GetSizer();
    // The sizer structure is: spacer(0), tabs(1..n), settings_dropdown, stretch_spacer, slice_button
    // Count: initial spacer + tabs + settings_dropdown = 1 + m_tabs.size() + 1
    // We want to insert after settings_dropdown, before stretch spacer
    // Sizer structure: spacer(0), tabs(1..n), 3 individual settings btns, search btn, settings dropdown, [webview here]
    int settings_btn_count = (m_print_settings_btn ? 3 : 0) + (m_search_btn ? 1 : 0) +
                             (m_settings_dropdown_btn ? 1 : 0);
    m_printer_webview_sizer_index = 1 + static_cast<int>(m_tabs.size()) + settings_btn_count;

    sizer->Insert(m_printer_webview_sizer_index, m_printer_webview_btn, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT,
                  GetScaledSmallMargin());

    // Re-evaluate settings layout since printer button width affects available space
    UpdateSettingsLayout(true);
}

void ModernTabBar::FitPrinterWebViewButton()
{
    if (!m_printer_webview_btn)
        return;

    wxClientDC dc(m_printer_webview_btn);
    dc.SetFont(m_printer_webview_btn->GetFont());
    wxCoord tw = 0, th = 0;
    dc.GetTextExtent(m_printer_webview_name, &tw, &th);
    int needed_w = 2 * GetScaledHMargin() + GetScaledDotSize() + GetScaledDotTextGap() + tw;
    int btn_w = std::max(needed_w, GetScaledButtonWidth());
    wxSize btn_sz(btn_w, GetScaledButtonHeight());
    m_printer_webview_btn->SetMinSize(btn_sz);
    m_printer_webview_btn->SetSize(btn_sz);
}

void ModernTabBar::SetPrinterWebViewName(const wxString &printerName)
{
    if (!m_printer_webview_btn || printerName == m_printer_webview_name)
        return;

    m_printer_webview_name = printerName;
    FitPrinterWebViewButton();
    // The new width changes the space left for the settings buttons
    UpdateSettingsLayout(true);
    m_printer_webview_btn->Refresh();
}

void ModernTabBar::HidePrinterWebViewTab()
{
    if (!m_printer_webview_btn)
        return;

    // Stop connection checker
    if (m_connection_checker)
    {
        m_connection_checker->StopPolling();
        m_connection_checker.reset();
    }

    // If printer webview was selected, select Prepare tab instead
    if (m_selected_tab == TAB_PRINTER_WEBVIEW)
    {
        SelectTab(TAB_PREPARE);
    }

    // Remove button from sizer and destroy
    wxSizer *sizer = GetSizer();
    sizer->Detach(m_printer_webview_btn);
    m_printer_webview_btn->Destroy();
    m_printer_webview_btn = nullptr;
    m_printer_webview_sizer_index = -1;
    m_connection_state = PrinterConnectionChecker::State::Unknown;

    // Re-evaluate settings layout since printer button removal frees space
    UpdateSettingsLayout(true);
}

void ModernTabBar::UpdatePrinterConnectionState(PrinterConnectionChecker::State state)
{
    if (m_connection_state == state)
        return;

    m_connection_state = state;

    if (m_printer_webview_btn)
    {
        m_printer_webview_btn->Refresh();
    }

    // Re-read the button's actions for the new connection state
    if (m_slice_button && UpdateExportActions())
        m_slice_button->Refresh();
}

void ModernTabBar::SelectPrinterWebViewTab()
{
    if (!m_printer_webview_btn)
        return;

    m_selected_tab = TAB_PRINTER_WEBVIEW;
    UpdateButtonStyles();
    UpdateSliceButtonVisibility();

    if (m_printer_webview_callback)
    {
        m_printer_webview_callback();
    }

    m_printer_webview_btn->Refresh();
}

void ModernTabBar::SetPrinterConfig(const DynamicPrintConfig *config)
{
    // Create connection checker if needed
    if (!m_connection_checker)
    {
        m_connection_checker = std::make_unique<PrinterConnectionChecker>([this](PrinterConnectionChecker::State state)
                                                                          { UpdatePrinterConnectionState(state); });
    }

    m_connection_checker->SetPrinterConfig(config);

    // Start polling if we have a printer webview tab
    if (m_printer_webview_btn && config)
    {
        m_connection_checker->StartPolling(20000); // 20 seconds
    }
    else
    {
        m_connection_checker->StopPolling();
    }
}

} // namespace DSKY
