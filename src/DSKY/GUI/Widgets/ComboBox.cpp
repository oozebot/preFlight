///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "ComboBox.hpp"
#include "UIColors.hpp"

#include <wx/dcgraph.h>

#include "../GUI_App.hpp"

BEGIN_EVENT_TABLE(ComboBox, TextInput)

EVT_LEFT_DOWN(ComboBox::mouseDown)
EVT_MOTION(ComboBox::mouseMove)
EVT_MOUSEWHEEL(ComboBox::mouseWheelMoved)
EVT_KEY_DOWN(ComboBox::keyDown)

// catch paint events
END_EVENT_TABLE()

/*
 * Called by the system of by wxWidgets when the panel needs
 * to be redrawn. You can also trigger this call by
 * calling Refresh()/Update().
 */

ComboBox::ComboBox(wxWindow *parent, wxWindowID id, const wxString &value, const wxPoint &pos, const wxSize &size,
                   int n, const wxString choices[], long style)
    : drop(texts, icons)
{
    text_off = style & CB_NO_TEXT;
    TextInput::Create(parent, "", value, (style & CB_NO_DROP_ICON) ? "" : "drop_down", pos, size,
                      style | wxTE_PROCESS_ENTER);
    drop.Create(this, style);

    m_readonly = (style & wxCB_READONLY) != 0;
    if (style & wxCB_READONLY)
        GetTextCtrl()->Hide();
    // After the hide, so a read-only combo's own window font is set (its text is drawn with it)
    // instead of the one inherited from a bold group box
    SetFont(DSKY::wxGetApp().normal_font());
    if (!(style & wxCB_READONLY))
        GetTextCtrl()->Bind(wxEVT_KEY_DOWN, &ComboBox::keyDown, this);

    SetBorderColor(TextInput::GetBorderColor());
    // Use UIColors to ensure correct theme colors on startup
    bool is_dark = DSKY::wxGetApp().dark_mode();
    SetBackgroundColour(is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight());
    SetForegroundColour(is_dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight());

    drop.Bind(wxEVT_COMBOBOX,
              [this](wxCommandEvent &e)
              {
                  SetSelection(e.GetInt());
                  e.SetEventObject(this);
                  e.SetId(GetId());
                  GetEventHandler()->ProcessEvent(e);
              });
    drop.Bind(EVT_DISMISS,
              [this](auto &)
              {
                  drop_down = false;
                  wxCommandEvent e(wxEVT_COMBOBOX_CLOSEUP);
                  GetEventHandler()->ProcessEvent(e);
              });

#ifdef __APPLE__
    this->Bind(wxEVT_SYS_COLOUR_CHANGED,
               [this](wxSysColourChangedEvent &event)
               {
                   event.Skip();
                   // A combo is an input field: keep the themed input background on appearance changes
                   // instead of adopting the parent panel's color. The parent's (lighter content) color
                   // left read-only combos - whose value is custom-drawn from this background - showing
                   // as a light box on macOS, while editable combos were masked by their themed text ctrl.
                   const bool is_dark = DSKY::wxGetApp().dark_mode();
                   SetBackgroundColour(is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight());
                   SetForegroundColour(is_dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight());
               });
#elif !defined(_WIN32)
    // GTK/Linux: keep the prior behavior (adopt the parent's background on appearance change).
    this->Bind(wxEVT_SYS_COLOUR_CHANGED,
               [this, parent](wxSysColourChangedEvent &event)
               {
                   event.Skip();
                   SetBackgroundColour(parent->GetBackgroundColour());
                   SetForegroundColour(parent->GetForegroundColour());
               });
#endif
    for (int i = 0; i < n; ++i)
        Append(choices[i]);
}

int ComboBox::GetSelection() const
{
    return drop.GetSelection();
}

void ComboBox::SetSelection(int n)
{
    drop.SetSelection(n);
    SetLabel(drop.GetValue());
    if (!fixed_icon && drop.selection >= 0)
        SetIcon(icons[drop.selection]);
}

void ComboBox::SetFixedIcon(const wxBitmapBundle &bundle)
{
    fixed_icon = true;
    TextInput::SetIcon(bundle);
}

void ComboBox::SetKeyboardSelection(bool enable)
{
    keyboard_selection = enable;
}

void ComboBox::Rescale()
{
    SetFont(DSKY::wxGetApp().normal_font());

    TextInput::Rescale();
    drop.Rescale();
}

void ComboBox::SysColorsChanged()
{
    // Call parent implementation first
    TextInput::SysColorsChanged();

    // Explicitly update DropDown colors for theme change
    bool is_dark = DSKY::wxGetApp().dark_mode();
    wxColour bg_color = is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
    wxColour fg_color = is_dark ? UIColors::InputForegroundDark() : UIColors::InputForegroundLight();
    wxColour disabled_fg = is_dark ? UIColors::InputForegroundDisabledDark() : UIColors::InputForegroundDisabledLight();

    drop.SetBackgroundColour(bg_color);
    // Keep the disabled state so a disabled dropdown dims like the text/spin inputs (don't clobber with a single color).
    drop.SetTextColor(StateColor(std::make_pair(disabled_fg, (int) StateColor::Disabled),
                                 std::make_pair(fg_color, (int) StateColor::Normal)));

    // Update selector colors for the dropdown items
    StateColor selector_bg(std::make_pair(wxcolour_to_rgb_int(UIColors::HighlightBackground()),
                                          (int) StateColor::Checked), // themed selection highlight
                           std::make_pair(bg_color, (int) StateColor::Normal));
    drop.SetSelectorBackgroundColor(selector_bg);
}

wxString ComboBox::GetValue() const
{
    return drop.GetSelection() >= 0 ? drop.GetValue() : GetLabel();
}

void ComboBox::SetValue(const wxString &value)
{
    drop.SetValue(value);
    SetLabel(value);
    if (!fixed_icon && drop.selection >= 0)
        SetIcon(icons[drop.selection]);
}

void ComboBox::SetLabel(const wxString &value)
{
    if (GetTextCtrl()->IsShown() || text_off)
        GetTextCtrl()->SetValue(value);
    else
        TextInput::SetLabel(value);
}

wxString ComboBox::GetLabel() const
{
    if (GetTextCtrl()->IsShown() || text_off)
        return GetTextCtrl()->GetValue();
    else
        return TextInput::GetLabel();
}

void ComboBox::SetTextLabel(const wxString &label)
{
    TextInput::SetLabel(label);
}

wxString ComboBox::GetTextLabel() const
{
    return TextInput::GetLabel();
}

bool ComboBox::SetFont(wxFont const &font)
{
    const bool set_drop_font = drop.SetFont(font);
    if (GetTextCtrl() && GetTextCtrl()->IsShown())
        return GetTextCtrl()->SetFont(font) && set_drop_font;
    return TextInput::SetFont(font) && set_drop_font;
}

bool ComboBox::SetBackgroundColour(const wxColour &colour)
{
    TextInput::SetBackgroundColour(colour);

    drop.SetBackgroundColour(colour);
    // Use UIColors for disabled background - NOT legacy constants!
    bool is_dark = DSKY::wxGetApp().dark_mode();
    wxColour disabled_bg = is_dark ? UIColors::InputBackgroundDisabledDark() : UIColors::InputBackgroundDisabledLight();
    wxColour normal_bg = is_dark ? UIColors::InputBackgroundDark() : UIColors::InputBackgroundLight();
    StateColor selector_colors(std::make_pair(clr_background_focused(), (int) StateColor::Checked),
                               std::make_pair(disabled_bg, (int) StateColor::Disabled),
                               std::make_pair(normal_bg, (int) StateColor::Normal));
    drop.SetSelectorBackgroundColor(selector_colors);

    return true;
}

bool ComboBox::SetForegroundColour(const wxColour &colour)
{
    TextInput::SetForegroundColour(colour);

    // Match the disabled foreground used by the text/spin inputs so a disabled dropdown dims consistently
    // (dropdowns can be disabled, e.g. dependent options).
    const bool is_dark = DSKY::wxGetApp().dark_mode();
    const wxColour disabled_fg = is_dark ? UIColors::InputForegroundDisabledDark()
                                         : UIColors::InputForegroundDisabledLight();
    drop.SetTextColor(StateColor(std::make_pair(disabled_fg, (int) StateColor::Disabled),
                                 std::make_pair(colour, (int) StateColor::Normal)));

    return true;
}

bool ComboBox::Enable(bool enable)
{
    bool changed = TextInput::Enable(enable);

    // A read-only combo normally hides its text control and custom-draws the value (TextInput label).
    // That custom GDI draw renders the themed disabled color differently from the native edit controls
    // used by the spin/text inputs. To keep the disabled appearance identical to those fields, show the
    // value through the native read-only text control while disabled, and restore the custom draw when
    // enabled (so click-to-open behaviour is unchanged). Gate on a real state transition so wx's enable
    // propagation (which re-fires Enable() as parents toggle) doesn't redo this work every call.
    if (changed && m_readonly && !text_off)
    {
        const wxString val = GetValue();
        GetTextCtrl()->ChangeValue(val);
        GetTextCtrl()->Show(!enable);
        // When the native edit is shown (disabled), clear the window label so labelSize is 0 and the text
        // control gets the FULL width in DoSetSize (it subtracts labelSize.x, which would otherwise reserve
        // space for the value twice and clip it, e.g. "Standard" -> "Stan"). When enabled, restore the label
        // for the custom-drawn value. SetLabel() calls messureSize() so labelSize updates before the resize.
        TextInput::SetLabel(enable ? val : wxString());

        // Re-lay-out the now-(in)visible text control to the full width. Skip if the combo has no real size
        // yet (disabled before its first sizer pass); the next layout runs DoSetSize and corrects it.
        const wxSize s = GetSize();
        if (s.x > 1 && s.y > 1)
        {
            const wxPoint p = GetPosition();
            SetSize(p.x, p.y, s.x, s.y, wxSIZE_FORCE);
        }
        Refresh();
    }

    return changed;
}

void ComboBox::SetBorderColor(StateColor const &color)
{
    TextInput::SetBorderColor(color);
    drop.SetBorderColor(color);
    drop.SetSelectorBorderColor(color);
}

int ComboBox::Append(const wxString &item, const wxBitmapBundle &bitmap)
{
    return Append(item, bitmap, nullptr);
}

int ComboBox::Append(const wxString &item, const wxBitmapBundle &bitmap, void *clientData)
{
    texts.push_back(item);
    icons.push_back(bitmap);
    datas.push_back(clientData);
    types.push_back(wxClientData_None);
    drop.Invalidate();
    return int(texts.size()) - 1;
}

int ComboBox::Insert(const wxString &item, const wxBitmapBundle &bitmap, unsigned int pos)
{
    return Insert(item, bitmap, pos, nullptr);
}

int ComboBox::Insert(const wxString &item, const wxBitmapBundle &bitmap, unsigned int pos, void *clientData)
{
    const int n = wxItemContainer::Insert(item, pos, clientData);
    if (n != wxNOT_FOUND)
        icons[n] = bitmap;
    return n;
}

void ComboBox::DoClear()
{
    texts.clear();
    icons.clear();
    datas.clear();
    types.clear();
    drop.Invalidate(true);
    if (GetTextCtrl()->IsShown() || text_off)
        GetTextCtrl()->Clear();
}

void ComboBox::DoDeleteOneItem(unsigned int pos)
{
    if (pos >= texts.size())
        return;
    texts.erase(texts.begin() + pos);
    icons.erase(icons.begin() + pos);
    datas.erase(datas.begin() + pos);
    types.erase(types.begin() + pos);
    const int selection = drop.GetSelection();
    drop.Invalidate(true);
    drop.SetSelection(selection);
}

unsigned int ComboBox::GetCount() const
{
    return texts.size();
}

wxString ComboBox::GetString(unsigned int n) const
{
    return n < texts.size() ? texts[n] : wxString{};
}

void ComboBox::SetString(unsigned int n, wxString const &value)
{
    if (n >= texts.size())
        return;
    texts[n] = value;
    drop.Invalidate();
    if (int(n) == drop.GetSelection())
        SetLabel(value);
}

wxBitmap ComboBox::GetItemBitmap(unsigned int n)
{
    return icons[n].GetBitmapFor(m_parent);
}

void ComboBox::OnKeyDown(wxKeyEvent &event)
{
    keyDown(event);
}

int ComboBox::DoInsertItems(const wxArrayStringsAdapter &items, unsigned int pos, void **clientData,
                            wxClientDataType type)
{
    if (pos > texts.size())
        return -1;
    for (size_t i = 0; i < items.GetCount(); ++i)
    {
        texts.insert(texts.begin() + pos, items[i]);
        icons.insert(icons.begin() + pos, wxNullBitmap);
        datas.insert(datas.begin() + pos, clientData ? clientData[i] : NULL);
        types.insert(types.begin() + pos, type);
        ++pos;
    }
    const int selection = drop.GetSelection();
    drop.Invalidate(true);
    drop.SetSelection(selection);
    return int(pos) - 1;
}

void *ComboBox::DoGetItemClientData(unsigned int n) const
{
    return n < texts.size() ? datas[n] : NULL;
}

void ComboBox::DoSetItemClientData(unsigned int n, void *data)
{
    if (n < texts.size())
        datas[n] = data;
}

void ComboBox::mouseDown(wxMouseEvent &event)
{
    SetFocus();

    // If a click-on-icon handler is set and the click is within the icon area, fire it instead of the dropdown
    if (HandleIconClick(event.GetPosition()))
        return;

    if (drop_down)
    {
        drop.Hide();
    }
    else if (drop.HasDismissLongTime())
    {
        drop.autoPosition();
        drop_down = true;
        drop.Popup();
        wxCommandEvent e(wxEVT_COMBOBOX_DROPDOWN);
        GetEventHandler()->ProcessEvent(e);
    }
}

void ComboBox::mouseMove(wxMouseEvent &event)
{
    wxRect ir = GetIconRect();
    if (HasIconClickHandler() && !ir.IsEmpty())
        SetCursor(ir.Contains(event.GetPosition()) ? wxCursor(wxCURSOR_HAND) : wxNullCursor);
    event.Skip();
}

void ComboBox::mouseWheelMoved(wxMouseEvent &event)
{
    // Don't change selection on mouse wheel - too easy to accidentally change settings while scrolling
    // Pass the event to parent for page scrolling
    event.Skip();
}

void ComboBox::keyDown(wxKeyEvent &event)
{
    int key_code = event.GetKeyCode();
    // Without keyboard selection the arrow keys leave the selection alone and pass on, so a parent may scroll
    if (!keyboard_selection &&
        (key_code == WXK_UP || key_code == WXK_DOWN || key_code == WXK_LEFT || key_code == WXK_RIGHT))
    {
        event.Skip();
        return;
    }
    switch (key_code)
    {
    case WXK_RETURN:
    {
        if (drop_down)
        {
            drop.DismissAndNotify();
            sendComboBoxEvent();
        }
        else if (drop.HasDismissLongTime())
        {
            drop.autoPosition();
            drop_down = true;
            drop.Popup();
            wxCommandEvent e(wxEVT_COMBOBOX_DROPDOWN);
            GetEventHandler()->ProcessEvent(e);
        }
        break;
    }
    case WXK_UP:
    {
        if (GetSelection() > 0)
            SetSelection(GetSelection() - 1);
        if (!drop.IsShown())
            sendComboBoxEvent();
        break;
    }
    case WXK_DOWN:
    {
        if (GetSelection() + 1 < int(texts.size()))
            SetSelection(GetSelection() + 1);
        if (!drop.IsShown())
            sendComboBoxEvent();
        break;
    }
    case WXK_LEFT:
    {
        if (HasFlag(wxCB_READONLY))
        {
            if (GetSelection() > 0)
                SetSelection(GetSelection() - 1);
            break;
        }
        const auto pos = GetTextCtrl()->GetInsertionPoint();
        if (pos > 0)
            GetTextCtrl()->SetInsertionPoint(pos - 1);
        break;
    }
    case WXK_RIGHT:
    {
        if (HasFlag(wxCB_READONLY))
        {
            if (GetSelection() + 1 < int(texts.size()))
                SetSelection(GetSelection() + 1);
            break;
        }
        const size_t pos = size_t(GetTextCtrl()->GetInsertionPoint());
        if (pos < GetLabel().Length())
            GetTextCtrl()->SetInsertionPoint(pos + 1);
        break;
    }
    case WXK_TAB:
        HandleAsNavigationKey(event);
        break;
    default:
    {
        // Type-ahead selects the first item starting with the typed character, unless keyboard selection is off
        if (keyboard_selection && drop.IsShown() && HasFlag(wxCB_READONLY))
        {
            for (size_t n = 0; n < texts.size(); n++)
            {
                if (texts[n].StartsWith(wxString(static_cast<char>(key_code))))
                {
                    SetSelection(int(n));
                    break;
                }
            }
        }
        event.Skip();
        break;
    }
    }
}

void ComboBox::OnEdit()
{
    auto value = GetTextCtrl()->GetValue();
    SetValue(value);
}

#ifdef __WIN32__

WXLRESULT ComboBox::MSWWindowProc(WXUINT nMsg, WXWPARAM wParam, WXLPARAM lParam)
{
    if (nMsg == WM_GETDLGCODE)
    {
        return DLGC_WANTALLKEYS;
    }
    return TextInput::MSWWindowProc(nMsg, wParam, lParam);
}

#endif

void ComboBox::sendComboBoxEvent()
{
    wxCommandEvent event(wxEVT_COMBOBOX, GetId());
    event.SetEventObject(this);
    event.SetInt(drop.GetSelection());
    event.SetString(drop.GetValue());
    GetEventHandler()->ProcessEvent(event);
}
