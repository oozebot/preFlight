///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "TextInput.hpp"
#include "GdiCache.hpp"
#include "ScrollBar.hpp"
#include "UIColors.hpp"

#include <wx/dcgraph.h>
#include <wx/menu.h>
#include <wx/panel.h>

#include "DSKY/GUI/GUI_App.hpp"

// DPI scaling helper functions
static int GetScaledSmallPadding()
{
    return (DSKY::wxGetApp().em_unit() * 4) / 10; // 4px at 100% DPI
}

static int GetScaledSmallMargin()
{
    return DSKY::wxGetApp().em_unit() / 2; // 5px at 100% DPI
}

static int GetScaledHeightPadding()
{
    return (DSKY::wxGetApp().em_unit() * 8) / 10; // 8px at 100% DPI
}

#ifdef _WIN32
#include <windows.h>
#include <uxtheme.h>
#pragma comment(lib, "uxtheme.lib")
#endif

BEGIN_EVENT_TABLE(TextInput, wxPanel)

EVT_PAINT(TextInput::paintEvent)

END_EVENT_TABLE()

/*
 * Called by the system of by wxWidgets when the panel needs
 * to be redrawn. You can also trigger this call by
 * calling Refresh()/Update().
 */

TextInput::TextInput()
    : label_color(std::make_pair(0x909090, (int) StateColor::Disabled),
                  std::make_pair(0x6B6B6B, (int) StateColor::Normal))
    , text_color(std::make_pair(0x909090, (int) StateColor::Disabled),
                 std::make_pair(0x262E30, (int) StateColor::Normal))
{
    if (DSKY::wxGetApp().suppress_round_corners())
        radius = 0;
    border_width = 1;
}

TextInput::~TextInput() {}

TextInput::TextInput(wxWindow *parent, wxString text, wxString label, wxString icon, const wxPoint &pos,
                     const wxSize &size, long style)
    : TextInput()
{
    Create(parent, text, label, icon, pos, size, style);
}

void TextInput::Create(wxWindow *parent, wxString text, wxString label, wxString icon, const wxPoint &pos,
                       const wxSize &size, long style)
{
    text_ctrl = nullptr;
    StaticBox::Create(parent, wxID_ANY, pos, size, style);
    wxWindow::SetLabel(label);

    state_handler.attach({&label_color, &text_color});
    state_handler.update_binds();
    const int small_padding = GetScaledSmallPadding();
    text_ctrl = new DSKY::ThemedTextCtrl(this, wxID_ANY, text, {small_padding, small_padding}, size,
                                         style | wxBORDER_NONE);
#ifdef __WXOSX__
    text_ctrl->OSXDisableAllSmartSubstitutions();
#endif // __WXOSX__
#ifdef _WIN32
    if (style & wxTE_MULTILINE)
    {
        // Hide the native scrollbar and use the custom themed ScrollBar.
        // Remove WS_VSCROLL to prevent native scrollbar from appearing.
        // The EDIT control still supports scrolling via EM_LINESCROLL and mouse wheel.
        HWND hwnd = (HWND) text_ctrl->GetHWND();
        LONG ws = GetWindowLong(hwnd, GWL_STYLE);
        ws &= ~(WS_VSCROLL | WS_HSCROLL);
        SetWindowLong(hwnd, GWL_STYLE, ws);
        SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);

        // Disable visual styles so custom bg colors work via WM_CTLCOLOREDIT
        SetWindowTheme(hwnd, L"", L"");

        m_scrollbar = new ScrollBar(this);

        // Scrollbar drag scrolls the text control
        m_scrollbar->Bind(wxEVT_SCROLL_THUMBTRACK,
                          [this](wxScrollEvent &e)
                          {
                              if (!text_ctrl)
                                  return;
                              HWND h = (HWND) text_ctrl->GetHWND();
                              int cur = (int) SendMessage(h, EM_GETFIRSTVISIBLELINE, 0, 0);
                              int target = e.GetPosition();
                              SendMessage(h, EM_LINESCROLL, 0, target - cur);
                          });

        // Sync scrollbar whenever text content or scroll position changes
        text_ctrl->Bind(wxEVT_TEXT,
                        [this](wxCommandEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SIZE,
                        [this](wxSizeEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SCROLLWIN_THUMBTRACK,
                        [this](wxScrollWinEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SCROLLWIN_THUMBRELEASE,
                        [this](wxScrollWinEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SCROLLWIN_LINEDOWN,
                        [this](wxScrollWinEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SCROLLWIN_LINEUP,
                        [this](wxScrollWinEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SCROLLWIN_PAGEDOWN,
                        [this](wxScrollWinEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_SCROLLWIN_PAGEUP,
                        [this](wxScrollWinEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        // Only scroll text content when the user has clicked inside the text area.
        // The flag is set on ThemedTextCtrl so its MSWWindowProc can intercept WM_MOUSEWHEEL
        // at the Win32 level (before the native EDIT control processes it).
        // Cleared on mouse-leave so scrolling past the control still scrolls the page.
        text_ctrl->Bind(wxEVT_LEFT_DOWN,
                        [this](wxMouseEvent &e)
                        {
                            text_ctrl->SetWheelScrollActive(true);
                            e.Skip();
                        });
        text_ctrl->Bind(wxEVT_LEAVE_WINDOW,
                        [this](wxMouseEvent &e)
                        {
                            text_ctrl->SetWheelScrollActive(false);
                            e.Skip();
                        });
        text_ctrl->Bind(wxEVT_MOUSEWHEEL,
                        [this](wxMouseEvent &e)
                        {
                            // When wheel scroll is active, the native EDIT handles scrolling
                            // via MSWWindowProc fall-through. Just sync our custom scrollbar.
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
        text_ctrl->Bind(wxEVT_KEY_DOWN,
                        [this](wxKeyEvent &e)
                        {
                            e.Skip();
                            CallAfter([this]() { SyncScrollbar(); });
                        });
    }
    else
    {
        // Single-line: disable visual styles for custom background color support
        SetWindowTheme((HWND) text_ctrl->GetHWND(), L"", L"");
    }
#endif
    text_ctrl->SetInitialSize(text_ctrl->GetBestSize());
    // Use UIColors to ensure correct theme colors on startup
    bool is_dark = DSKY::wxGetApp().dark_mode();
    wxColour bg_color = is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
    wxColour fg_color = is_dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight();
    SetBackgroundColour(bg_color);
    SetForegroundColour(fg_color);
    // Set themed colors on the internal text control - these will persist through theme changes
    text_ctrl->SetThemedColors(bg_color, fg_color);

#ifdef __APPLE__
    // Constructor label_color defaults are light-mode. Update for dark mode.
    if (is_dark)
    {
        label_color = StateColor(std::make_pair(wxColour(0x6E, 0x76, 0x81), (int) StateColor::Disabled),
                                 std::make_pair(UIColors::SecondaryTextDark(), (int) StateColor::Normal));
        text_color = StateColor(std::make_pair(wxColour(0x6E, 0x76, 0x81), (int) StateColor::Disabled),
                                std::make_pair(fg_color, (int) StateColor::Normal));
    }
#endif

    state_handler.attach_child(text_ctrl);

    text_ctrl->Bind(wxEVT_KILL_FOCUS,
                    [this](auto &e)
                    {
                        OnEdit();
                        e.SetId(GetId());
                        ProcessEventLocally(e);
                        e.Skip();
                    });
    text_ctrl->Bind(wxEVT_TEXT_ENTER,
                    [this](auto &e)
                    {
                        OnEdit();
                        e.SetId(GetId());
                        ProcessEventLocally(e);
                    });
    text_ctrl->Bind(wxEVT_TEXT,
                    [this](auto &e)
                    {
                        e.SetId(GetId());
                        ProcessEventLocally(e);
                    });
    // Custom context menu with only the essentials (no IME/Unicode/Reading order clutter)
    text_ctrl->Bind(wxEVT_CONTEXT_MENU,
                    [this](wxContextMenuEvent &)
                    {
                        wxTextCtrl *tc = text_ctrl;
                        wxMenu menu;

                        menu.Append(wxID_UNDO, _L("Undo"));
                        menu.AppendSeparator();
                        menu.Append(wxID_CUT, _L("Cut"));
                        menu.Append(wxID_COPY, _L("Copy"));
                        menu.Append(wxID_PASTE, _L("Paste"));
                        menu.Append(wxID_DELETE, _L("Delete"));

                        menu.Enable(wxID_UNDO, tc->CanUndo());
                        bool has_sel = tc->GetStringSelection().length() > 0;
                        menu.Enable(wxID_CUT, has_sel && tc->IsEditable());
                        menu.Enable(wxID_COPY, has_sel);
                        menu.Enable(wxID_DELETE, has_sel && tc->IsEditable());
                        menu.Enable(wxID_PASTE, tc->IsEditable() && tc->CanPaste());

                        menu.Bind(wxEVT_MENU,
                                  [tc](wxCommandEvent &evt)
                                  {
                                      switch (evt.GetId())
                                      {
                                      case wxID_UNDO:
                                          tc->Undo();
                                          break;
                                      case wxID_CUT:
                                          tc->Cut();
                                          break;
                                      case wxID_COPY:
                                          tc->Copy();
                                          break;
                                      case wxID_PASTE:
                                          tc->Paste();
                                          break;
                                      case wxID_DELETE:
                                          tc->RemoveSelection();
                                          break;
                                      }
                                  });

                        tc->PopupMenu(&menu);
                    });

    if (!icon.IsEmpty())
    {
        this->drop_down_icon = ScalableBitmap(this, icon.ToStdString(), 16);
        this->Bind(wxEVT_LEFT_DOWN,
                   [this](wxMouseEvent &event)
                   {
                       const wxPoint pos = event.GetLogicalPosition(wxClientDC(this));
                       if (OnClickDropDownIcon && dd_icon_rect.Contains(pos))
                           OnClickDropDownIcon();
                       event.Skip();
                   });
    }
    messureSize();
}

void TextInput::SetLabel(const wxString &label)
{
    wxWindow::SetLabel(label);
    messureSize();
    Refresh();
}

void TextInput::SetDisplayOnly(bool enable)
{
    if (text_ctrl == nullptr || display_only == enable)
        return;
    display_only = enable;
    // The hidden inner control keeps the value; render() draws the window label in its place
    const bool had_focus = enable && text_ctrl->HasFocus();
    text_ctrl->Show(!enable);
    // A hidden native control would keep the keyboard focus and take typing
    if (had_focus)
        text_ctrl->Navigate();
    wxWindow::SetLabel(enable ? text_ctrl->GetValue() : wxString());
    messureSize();
    Refresh();
}

int TextInput::DisplayWidthFor(const wxString &sample) const
{
    // As render() lays them out: the margin, the edit control's margin (none when display-only), the left icon and
    // the margin after it, the text, the gap before the right icon (half a margin when display-only), the right icon
    // and its inset from the edge
    const int small_margin = GetScaledSmallMargin();
    const int text_start = small_margin + ((display_only || text_ctrl == nullptr) ? 0 : text_ctrl->GetMargins().x);
    const int left_icon = icon.IsOk() ? get_preferred_size(icon, m_parent).x + small_margin : 0;
    const int right_gap = display_only ? small_margin / 2 : small_margin;
    const wxSize icon_size = drop_down_icon.bmp().IsOk() ? drop_down_icon.GetSize() : wxSize(0, 0);
    const int icon_inset = icon_size.y > 0 ? (GetSize().y - icon_size.y) / 2 : 0;
    return text_start + left_icon + GetTextExtent(sample).x + right_gap + icon_size.x + icon_inset + 1;
}

bool TextInput::SetBackgroundColour(const wxColour &colour)
{
    // Use UIColors for disabled background - NOT legacy constants!
    bool is_dark = DSKY::wxGetApp().dark_mode();
    wxColour disabled_bg = is_dark ? UIColors::InputBackgroundDisabledDark() : UIColors::InputBackgroundDisabledLight();
    const StateColor clr_state(std::make_pair(disabled_bg, (int) StateColor::Disabled),
                               std::make_pair(clr_background_focused(), (int) StateColor::Checked),
                               std::make_pair(colour, (int) StateColor::Focused),
                               std::make_pair(colour, (int) StateColor::Normal));

    SetBackgroundColor(clr_state);
    if (text_ctrl)
        text_ctrl->SetBackgroundColour(colour);

    return true;
}

bool TextInput::SetForegroundColour(const wxColour &colour)
{
    // Use UIColors for disabled foreground - NOT legacy constants!
    bool is_dark = DSKY::wxGetApp().dark_mode();
    wxColour disabled_fg = is_dark ? UIColors::InputForegroundDisabledDark() : UIColors::InputForegroundDisabledLight();
    const StateColor clr_state(std::make_pair(disabled_fg, (int) StateColor::Disabled),
                               std::make_pair(colour, (int) StateColor::Normal));

    SetLabelColor(clr_state);
    SetTextColor(clr_state);

    // Actually apply the color to text_ctrl!
    if (text_ctrl)
        text_ctrl->SetForegroundColour(colour);

    return true;
}

void TextInput::SetValue(const wxString &value)
{
    if (text_ctrl)
        text_ctrl->SetValue(value);
    // A display-only field draws the value as its label
    if (display_only)
    {
        wxWindow::SetLabel(value);
        messureSize();
        Refresh();
    }
}

wxString TextInput::GetValue()
{
    if (text_ctrl)
        return text_ctrl->GetValue();
    return wxEmptyString;
}

void TextInput::SetSelection(long from, long to)
{
    if (text_ctrl)
        text_ctrl->SetSelection(from, to);
}

void TextInput::SysColorsChanged()
{
    bool is_dark = DSKY::wxGetApp().dark_mode();

    // Use UIColors namespace for centralized color management
    wxColour bg_normal = is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
    wxColour fg_normal = is_dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight();

    // Set wxWindow background (needed for proper rendering)
    SetBackgroundColour(bg_normal);
    SetForegroundColour(fg_normal);

#ifdef __APPLE__
    // Update label color for current theme.
    // Constructor defaults are light-mode colors; macOS needs explicit update.
    // A read-only combo or a display-only field draws its value as the label; a unit beside an edit stays secondary
    const bool label_is_value = display_only || (text_ctrl != nullptr && !text_ctrl->IsShown());
    wxColour lbl_clr = label_is_value ? fg_normal
                                      : (is_dark ? UIColors::SecondaryTextDark() : UIColors::SecondaryTextLight());
    wxColour lbl_dis = is_dark ? wxColour(0x6E, 0x76, 0x81) : wxColour(0x90, 0x90, 0x90);
    label_color = StateColor(std::make_pair(lbl_dis, (int) StateColor::Disabled),
                             std::make_pair(lbl_clr, (int) StateColor::Normal));
#endif

    // Apply themed colors to internal text control
    if (text_ctrl)
    {
        wxColour text_bg = bg_normal, text_fg = fg_normal;
#if defined(__APPLE__)
        // A disabled field keeps the colours Enable(false) gave it: Windows picks them when it paints,
        // here the text control shows the colours set last
        if (!IsThisEnabled())
        {
            text_bg = is_dark ? UIColors::InputBackgroundDisabledDark() : UIColors::InputBackgroundDisabledLight();
            text_fg = is_dark ? UIColors::InputForegroundDisabledDark() : UIColors::InputForegroundDisabledLight();
        }
#elif !defined(_WIN32)
        // A disabled field keeps the colours Enable(false) gave it, as on macOS
        if (!IsThisEnabled())
        {
            text_bg = background_color.colorForStates(state_handler.states());
            text_fg = text_color.colorForStates(state_handler.states());
        }
#endif
        text_ctrl->SetThemedColors(text_bg, text_fg);
#ifdef _WIN32
        // Single-line and multiline edit controls both have visual styles disabled
        // so WM_CTLCOLOREDIT brush returns work. Just force a repaint.
        RedrawWindow((HWND) text_ctrl->GetHWND(), NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
#endif
    }

    // Refresh the custom scrollbar on theme change
    if (m_scrollbar)
        m_scrollbar->sys_color_changed();

    if (this->drop_down_icon.bmp().IsOk())
        this->drop_down_icon.sys_color_changed();
}

void TextInput::SetIcon(const wxBitmapBundle &icon_in)
{
    icon = icon_in;
}

void TextInput::SetLabelColor(StateColor const &color)
{
    label_color = color;
    state_handler.update_binds();
}

void TextInput::SetTextColor(StateColor const &color)
{
    text_color = color;
    state_handler.update_binds();
    if (text_ctrl)
        text_ctrl->SetForegroundColour(text_color.colorForStates(state_handler.states()));
}

void TextInput::SetBGColor(StateColor const &color)
{
    background_color = color;
    state_handler.update_binds();
}

void TextInput::SetCtrlSize(wxSize const &size)
{
    StaticBox::SetInitialSize(size);
    Rescale();
}

void TextInput::Rescale()
{
    if (text_ctrl)
        text_ctrl->SetInitialSize(text_ctrl->GetBestSize());

    messureSize();
    Refresh();
}

void TextInput::SyncScrollbar()
{
#ifdef _WIN32
    if (!m_scrollbar || !text_ctrl || !text_ctrl->IsMultiLine())
        return;

    HWND hwnd = (HWND) text_ctrl->GetHWND();

    // Get scroll metrics from the EDIT control
    int total_lines = (int) SendMessage(hwnd, EM_GETLINECOUNT, 0, 0);
    int first_visible = (int) SendMessage(hwnd, EM_GETFIRSTVISIBLELINE, 0, 0);

    // Estimate visible lines from control height and font height
    wxClientDC dc(text_ctrl);
    dc.SetFont(text_ctrl->GetFont());
    int line_h = dc.GetCharHeight();
    int visible_lines = line_h > 0 ? (text_ctrl->GetClientSize().y / line_h) : 1;
    if (visible_lines < 1)
        visible_lines = 1;

    m_scrollbar->SetScrollbar(first_visible, visible_lines, total_lines, visible_lines);

    // Only show scrollbar when content exceeds visible area
    bool needs_scroll = total_lines > visible_lines;
    if (needs_scroll != m_scrollbar->IsShown())
    {
        m_scrollbar->Show(needs_scroll);
        // Re-layout to reclaim/give space for the scrollbar
        wxSize size = GetSize();
        DoSetSize(GetPosition().x, GetPosition().y, size.x, size.y, 0);
    }
#endif
}

bool TextInput::SetFont(const wxFont &font)
{
    bool ret = StaticBox::SetFont(font);
    if (text_ctrl)
        return ret && text_ctrl->SetFont(font);
    return ret;
}

bool TextInput::Enable(bool enable)
{
    // On Windows, disabled native edit controls ignore SetBackgroundColour and use system colors.
    // ThemedTextCtrl handles this via WM_CTLCOLOREDIT interception.
    // We still make it read-only to prevent input while "disabled".
#ifdef _WIN32
    // Use IsThisEnabled() (own state only) rather than IsEnabled() (checks parent chain).
    // IsEnabled() returns false when a parent is disabled, which would cause EVT_ENABLE_CHANGED
    // to fire spuriously, toggling the StateHandler's Enabled bit and leaving controls looking
    // disabled even after the parent is re-enabled.
    bool changed = wxWindowBase::IsThisEnabled() != enable;
    wxWindow::Enable(enable);

    if (changed && text_ctrl)
    {
        text_ctrl->SetEditable(enable);

        bool dark = DSKY::wxGetApp().dark_mode();
        wxColour bg_color, fg_color;
        if (enable)
        {
            bg_color = dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
            fg_color = dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight();
        }
        else
        {
            bg_color = dark ? UIColors::InputBackgroundDisabledDark() : UIColors::InputBackgroundDisabledLight();
            fg_color = dark ? UIColors::InputForegroundDisabledDark() : UIColors::InputForegroundDisabledLight();
        }

        // Use ThemedTextCtrl's themed colors for reliable Windows color handling
        text_ctrl->SetThemedColors(bg_color, fg_color);

        // Send EVT_ENABLE_CHANGED before the refresh so state_handler is updated first
        wxCommandEvent e(EVT_ENABLE_CHANGED);
        e.SetEventObject(this);
        GetEventHandler()->ProcessEvent(e);

        // Force the edit control to repaint - RedrawWindow triggers WM_CTLCOLOREDIT
        RedrawWindow((HWND) text_ctrl->GetHWND(), NULL, NULL, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
        Refresh();
    }
    return changed;
#elif defined(__APPLE__)
    // macOS takes the same approach as Windows. A disabled native NSTextField ignores
    // the themed colors and shows the system disabled appearance. Keep text_ctrl enabled
    // but read-only, and set colors explicitly via ThemedTextCtrl.
    bool changed = wxWindowBase::IsThisEnabled() != enable;
    wxWindow::Enable(enable);

    if (changed && text_ctrl)
    {
        text_ctrl->SetEditable(enable);

        bool dark = DSKY::wxGetApp().dark_mode();
        wxColour bg_color, fg_color;
        if (enable)
        {
            bg_color = dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
            fg_color = dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight();
        }
        else
        {
            bg_color = dark ? UIColors::InputBackgroundDisabledDark() : UIColors::InputBackgroundDisabledLight();
            fg_color = dark ? UIColors::InputForegroundDisabledDark() : UIColors::InputForegroundDisabledLight();
        }
        text_ctrl->SetThemedColors(bg_color, fg_color);

        wxCommandEvent e(EVT_ENABLE_CHANGED);
        e.SetEventObject(this);
        GetEventHandler()->ProcessEvent(e);

        Refresh();
    }
    return changed;
#else
    bool result = text_ctrl->Enable(enable) && wxWindow::Enable(enable);
    if (result)
    {
        wxCommandEvent e(EVT_ENABLE_CHANGED);
        e.SetEventObject(this);
        GetEventHandler()->ProcessEvent(e);
        text_ctrl->SetBackgroundColour(background_color.colorForStates(state_handler.states()));
        text_ctrl->SetForegroundColour(text_color.colorForStates(state_handler.states()));
    }
    return result;
#endif
}

bool TextInput::AcceptsFocus() const
{
    return !display_only && wxNavigationEnabled<StaticBox>::AcceptsFocus();
}

bool TextInput::AcceptsFocusRecursively() const
{
    return !display_only && wxNavigationEnabled<StaticBox>::AcceptsFocusRecursively();
}

bool TextInput::AcceptsFocusFromKeyboard() const
{
    return !display_only && wxNavigationEnabled<StaticBox>::AcceptsFocusFromKeyboard();
}

void TextInput::SetMinSize(const wxSize &size)
{
    wxSize size2 = size;
    if (size2.y < 0)
    {
#ifdef __WXMAC__
        if (GetPeer()) // peer is not ready in Create on mac
#endif
            size2.y = GetSize().y;
    }
    wxWindow::SetMinSize(size2);
}

void TextInput::DoSetSize(int x, int y, int width, int height, int sizeFlags)
{
    wxWindow::DoSetSize(x, y, width, height, sizeFlags);
    if (sizeFlags & wxSIZE_USE_EXISTING)
        return;
    wxSize size = GetSize();
    const int small_margin = GetScaledSmallMargin();
    wxPoint textPos = {small_margin, 0};
    if (this->icon.IsOk())
    {
        wxSize szIcon = get_preferred_size(icon, m_parent);
        textPos.x += szIcon.x;
    }
    wxSize dd_icon_size = wxSize(0, 0);
    if (this->drop_down_icon.bmp().IsOk())
        dd_icon_size = this->drop_down_icon.GetSize();

    bool align_right = GetWindowStyle() & wxRIGHT;
    if (align_right)
        textPos.x += labelSize.x;
    if (text_ctrl)
    {
        wxSize textSize = text_ctrl->GetBestSize();
        if (textSize.y > size.y)
        {
            // Don't allow to set internal control height more, then its initial height
            textSize.y = text_ctrl->GetSize().y;
        }
#ifdef _WIN32
        // A client DC's content scale on Windows, read without creating one on every resize
        const double content_scale = GetDPIScaleFactor();
#else
        const double content_scale = wxClientDC(this).GetContentScaleFactor();
#endif
        const int r_shift = int(dd_icon_size.x == 0 ? (3. * content_scale) : ((size.y - dd_icon_size.y) / 2));
        // Reserve space for the custom scrollbar on multiline controls (only when visible)
        int scrollbar_w = (m_scrollbar && m_scrollbar->IsShown()) ? ScrollBar::GetScaledScrollbarWidth() : 0;
        textSize.x = size.x - textPos.x - labelSize.x - dd_icon_size.x - r_shift - scrollbar_w;
        if (textSize.x < -1)
            textSize.x = -1;
        text_ctrl->SetSize(textSize);
        text_ctrl->SetPosition({textPos.x, (size.y - textSize.y) / 2});

        // Position custom scrollbar at right edge of text area
        if (m_scrollbar && m_scrollbar->IsShown())
        {
            int sb_x = textPos.x + textSize.x;
            int sb_y = (size.y - textSize.y) / 2;
            m_scrollbar->SetSize(sb_x, sb_y, scrollbar_w, textSize.y);
            SyncScrollbar();
        }
    }
}

void TextInput::DoSetToolTipText(wxString const &tip)
{
    wxWindow::DoSetToolTipText(tip);
    text_ctrl->SetToolTip(tip);
}

void TextInput::paintEvent(wxPaintEvent &evt)
{
    // depending on your system you may need to look at double-buffered dcs
    wxPaintDC dc(this);
    render(dc);
}

/*
 * Here we do the actual rendering. I put it in a separate
 * method so that it can work no matter what type of DC
 * (e.g. wxPaintDC or wxClientDC) is used.
 */
void TextInput::render(wxDC &dc)
{
    StaticBox::render(dc);
    int states = state_handler.states();
    wxSize size = GetSize();
    bool align_right = GetWindowStyle() & wxRIGHT;
    const int small_margin = GetScaledSmallMargin();
    // start draw
    // A display-only field has no edit control to align with, so its text starts at the margin alone
    wxPoint pt = {small_margin + (display_only ? 0 : text_ctrl->GetMargins().x), 0};
    if (icon.IsOk())
    {
        wxSize szIcon = get_preferred_size(icon, m_parent);
        pt.y = (size.y - szIcon.y) / 2;
        icon_rect = wxRect(pt, szIcon);
#ifdef __WXGTK3__
        dc.DrawBitmap(icon.GetBitmap(szIcon), pt);
#else
        dc.DrawBitmap(icon.GetBitmapFor(m_parent), pt);
#endif
        pt.x += szIcon.x + small_margin;
    }
    else
    {
        icon_rect = wxRect();
    }

    // drop_down_icon draw
    wxPoint pt_r = {size.x, 0};
    if (drop_down_icon.bmp().IsOk())
    {
        wxSize szIcon = drop_down_icon.GetSize();
        pt_r.y = (size.y - szIcon.y) / 2;
        pt_r.x -= szIcon.x + pt_r.y;
        dd_icon_rect = wxRect(pt_r, szIcon);
        dc.DrawBitmap(drop_down_icon.get_bitmap(), pt_r);
        // Half the gap before the icon when the text is drawn, which has no caret to keep clear of it
        pt_r.x -= display_only ? GetScaledSmallMargin() / 2 : GetScaledSmallMargin();
    }

    auto text = wxWindow::GetLabel();
    if (!text_ctrl->IsShown() && !text.IsEmpty())
    {
        wxSize textSize = text_ctrl->GetSize();
        if (align_right)
        {
            pt.x += textSize.x;
            pt.y = (size.y + textSize.y) / 2 - labelSize.y;
        }
        else
        {
            if (ellipsize_label && pt.x + labelSize.x > pt_r.x)
                text = wxControl::Ellipsize(text, dc, wxELLIPSIZE_END, pt_r.x - pt.x);
            pt.y = (size.y - labelSize.y) / 2;
        }
        dc.SetTextForeground(label_color.colorForStates(states));
        dc.SetFont(GetFont());
        if (!ellipsize_label && !align_right)
        {
            // Cut at the field's edge instead of shortening with an ellipsis
            dc.SetClippingRegion(pt.x, 0, std::max(0, pt_r.x - pt.x), size.y);
            dc.DrawText(text, pt);
            dc.DestroyClippingRegion();
        }
        else
            dc.DrawText(text, pt);
    }
}

#ifdef _WIN32
WXLRESULT TextInput::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam)
{
    // Handle WM_CTLCOLOREDIT and WM_CTLCOLORSTATIC from our child ThemedTextCtrl
    // These messages are sent to the PARENT window when the edit control needs painting
    if (nMsg == WM_CTLCOLOREDIT || nMsg == WM_CTLCOLORSTATIC)
    {
        // Get colors based on current theme AND enabled state
        bool is_dark = DSKY::wxGetApp().dark_mode();
        bool is_enabled = IsEnabled();
        wxColour bgColor, fgColor;
        if (is_enabled)
        {
            bgColor = is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
            fgColor = is_dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight();
        }
        else
        {
            bgColor = is_dark ? UIColors::InputBackgroundDisabledDark() : UIColors::InputBackgroundDisabledLight();
            fgColor = is_dark ? UIColors::InputForegroundDisabledDark() : UIColors::InputForegroundDisabledLight();
        }

        HDC hdc = (HDC) wParam;
        ::SetBkColor(hdc, RGB(bgColor.Red(), bgColor.Green(), bgColor.Blue()));
        ::SetTextColor(hdc, RGB(fgColor.Red(), fgColor.Green(), fgColor.Blue()));
        ::SetBkMode(hdc, OPAQUE);

        // The process-wide brush of the current colour, so a theme or enable change needs no invalidation
        HBRUSH brush = DSKY::GdiCache::shared_solid_brush(RGB(bgColor.Red(), bgColor.Green(), bgColor.Blue()));
        if (brush != NULL)
            return (WXLRESULT) brush;
    }
    return wxNavigationEnabled<StaticBox>::MSWWindowProc(nMsg, wParam, lParam);
}
#endif

void TextInput::messureSize()
{
    wxSize size = GetSize();
    wxClientDC dc(this);
    labelSize = dc.GetTextExtent(wxWindow::GetLabel());

    const wxSize textSize = text_ctrl->GetSize();
    const wxSize iconSize = drop_down_icon.bmp().IsOk() ? drop_down_icon.GetSize() : wxSize(0, 0);
    const int height_padding = GetScaledHeightPadding();
    size.y = ((textSize.y > iconSize.y) ? textSize.y : iconSize.y) + height_padding;

    wxSize minSize = size;
    minSize.x = GetMinWidth();
    SetMinSize(minSize);
    SetSize(size);
}
