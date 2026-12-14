///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "CustomMenu.hpp"
#include "CustomMenuBar.hpp"
#include "CustomMenuChain.hpp"
#include "UIColors.hpp"
#include "../GUI_App.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"

#include <wx/dcbuffer.h>
#include <wx/display.h>
#include <wx/utils.h>

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include "../../Utils/MacDarkMode.hpp"
#elif defined(__WXGTK__)
#include <gtk/gtk.h>
#endif

namespace DSKY
{
using namespace Luminary;

#ifdef __linux__
// Detect labwc compositor to disable rounded popup corners.
// labwc's XWayland doesn't honor the X11 Shape extension, so rounded
// corners show opaque dark fill instead of transparency.
static bool IsLabwcCompositor()
{
    static int s_cached = -1;
    if (s_cached >= 0)
        return s_cached != 0;

    s_cached = 0;
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    if (desktop && std::string(desktop).find("labwc") != std::string::npos)
        s_cached = 1;
    return s_cached != 0;
}
#endif

// ============================================================================
// CustomMenuItem Implementation
// ============================================================================

CustomMenuItem::CustomMenuItem(int id, const wxString &label, const wxBitmapBundle &icon, bool enabled, bool checkable,
                               bool checked)
    : id(id), icon(icon), enabled(enabled), checked(checked), checkable(checkable), isSeparator(false)
{
    parseLabel(label);
}

CustomMenuItem CustomMenuItem::Separator()
{
    CustomMenuItem item(wxID_SEPARATOR, wxEmptyString);
    item.isSeparator = true;
    return item;
}

CustomMenuItem::CustomMenuItem(int id, const wxString &label, std::shared_ptr<CustomMenu> submenu,
                               const wxBitmapBundle &icon)
    : id(id), icon(icon), enabled(true), checked(false), checkable(false), isSeparator(false), submenu(submenu)
{
    parseLabel(label);
}

wxString CustomMenuItem::SourceLabel(const wxMenuItem &item)
{
    if (!item.IsSubMenu())
        return item.GetItemLabel();
    // Stripping the menu codes turns && into one &, which the item would then take for an accelerator's mark and not
    // draw. Each && is set aside as a character no label holds while the label is stripped, and then put back, so the
    // item draws it as one &. A label with no && is stripped as it always was.
    const wxString aside = wxString(wxUniChar(0x0001));
    const wxString doubled = wxString(L"&&");
    wxString label = item.GetItemLabel();
    label.Replace(doubled, aside);
    label = wxMenuItem::GetLabelText(label);
    label.Replace(aside, doubled);
    return label;
}

void CustomMenuItem::parseLabel(const wxString &labelText)
{
    label = labelText;

    // Extract shortcut (after \t)
    int tabPos = label.Find('\t');
    if (tabPos != wxNOT_FOUND)
    {
        shortcut = label.Mid(tabPos + 1);
        // A non-breaking space after the tab keeps the text from becoming an accelerator and is not drawn
        shortcut.Replace(wxString(L"\u00A0"), wxString());
        displayLabel = label.Left(tabPos);
    }
    else
    {
        displayLabel = label;
    }

    // A single & marks the next character as the accelerator (the first one counts) and is not drawn; && is one & of
    // the text and no accelerator, as the native menus read it
    wxString drawn;
    for (size_t i = 0; i < displayLabel.Length(); ++i)
    {
        const wxUniChar c = displayLabel[i];
        if (c != '&')
        {
            drawn += c;
            continue;
        }
        if (i + 1 < displayLabel.Length() && displayLabel[i + 1] == '&')
        {
            drawn += c;
            ++i;
        }
        else if (i + 1 < displayLabel.Length() && accelerator == 0)
            accelerator = wxToupper(displayLabel[i + 1]);
    }
    displayLabel = drawn;
}

// ============================================================================
// CustomMenu Implementation
// ============================================================================

wxBEGIN_EVENT_TABLE(CustomMenu, wxPopupTransientWindow) EVT_PAINT(CustomMenu::OnPaint)
    EVT_MOTION(CustomMenu::OnMouseMove) EVT_LEFT_DOWN(CustomMenu::OnMouseDown) EVT_LEFT_UP(CustomMenu::OnMouseUp)
        EVT_LEAVE_WINDOW(CustomMenu::OnMouseLeave) EVT_KEY_DOWN(CustomMenu::OnKeyDown) wxEND_EVENT_TABLE()

    // Static members
    std::weak_ptr<CustomMenu> CustomMenu::s_activeContextMenu;
std::set<CustomMenu *> CustomMenu::s_boundMenus;

// ============================================================================
// Static Submenu Timer - NOT owned by any window to avoid destruction issues
// ============================================================================

// Forward declaration for timer callback
static void HandleSubmenuTimerCallback(CustomMenu *menu, int itemIndex);

namespace
{
// Whether the timer exists: false before its first use and again once it is destroyed at exit
bool s_submenuTimerAlive = false;

class SubmenuTimer : public wxTimer
{
public:
    SubmenuTimer() { s_submenuTimerAlive = true; }
    ~SubmenuTimer() override { s_submenuTimerAlive = false; }

    void SetTarget(CustomMenu *menu, int itemIndex)
    {
        m_menu = menu;
        m_itemIndex = itemIndex;
    }

    void ClearTarget()
    {
        m_menu = nullptr;
        m_itemIndex = -1;
    }

    // The menu the pending fire acts on, or null when nothing is pending
    CustomMenu *Target() const { return m_menu; }

    void Notify() override
    {
        if (!wxTheApp || !wxTheApp->IsMainLoopRunning())
        {
            Stop();
            ClearTarget();
            return;
        }

        CustomMenu *menu = m_menu;
        int itemIndex = m_itemIndex;
        ClearTarget();

        // Call the static handler function (defined after CustomMenu class)
        HandleSubmenuTimerCallback(menu, itemIndex);
    }

private:
    CustomMenu *m_menu{nullptr};
    int m_itemIndex{-1};
};

SubmenuTimer *GetSubmenuTimer()
{
    static SubmenuTimer timer; // Static lifetime - never destroyed until process exit
    return &timer;
}
} // namespace

// ============================================================================
// CustomMenuMouseFilter implementation
// ============================================================================

CustomMenuMouseFilter *CustomMenuMouseFilter::s_instance = nullptr;
int CustomMenuMouseFilter::s_refCount = 0;
wxWindow *CustomMenuMouseFilter::s_escapePopup = nullptr;
std::function<void()> CustomMenuMouseFilter::s_escapeClose;

void CustomMenuMouseFilter::Install()
{
    if (s_refCount == 0)
    {
        s_instance = new CustomMenuMouseFilter();
        wxEvtHandler::AddFilter(s_instance);
    }
    s_refCount++;
}

void CustomMenuMouseFilter::Uninstall()
{
    if (s_refCount > 0)
    {
        s_refCount--;
        if (s_refCount == 0 && s_instance)
        {
            wxEvtHandler::RemoveFilter(s_instance);
            delete s_instance;
            s_instance = nullptr;
        }
    }
}

void CustomMenuMouseFilter::RegisterEscapePopup(wxWindow *popup, std::function<void()> close)
{
    if (popup == nullptr)
        return;
    if (s_escapePopup == popup)
    {
        s_escapeClose = std::move(close);
        return;
    }
    if (s_escapePopup != nullptr)
        UnregisterEscapePopup(s_escapePopup);
    s_escapePopup = popup;
    s_escapeClose = std::move(close);
    Install();
}

void CustomMenuMouseFilter::UnregisterEscapePopup(wxWindow *popup)
{
    if (popup == nullptr || popup != s_escapePopup)
        return;
    s_escapePopup = nullptr;
    s_escapeClose = nullptr;
    Uninstall();
}

bool CustomMenuMouseFilter::CloseShownPopupOnEscape()
{
    if (CustomMenu::CloseActiveMenuOnEscape())
        return true;
    if (s_escapePopup == nullptr || !s_escapePopup->IsShown() || !s_escapeClose)
        return false;
    // A copy: closing the popup unregisters it, which clears s_escapeClose
    const std::function<void()> close = s_escapeClose;
    close();
    DBG_COUNT_LOAD("GUI_COMBO_LIST_CLOSED_BY_ESCAPE");
    return true;
}

int CustomMenuMouseFilter::FilterMenuKeyPress(const wxKeyEvent &key)
{
    const int code = key.GetKeyCode();
    const std::shared_ptr<CustomMenu> active = CustomMenu::s_activeContextMenu.lock();
    if (active == nullptr || !active->IsShown() || active->m_keysPassThrough)
    {
        // A press the menu does not take: its release is not the menu's either
        m_keysTaken.erase(code);
        return Event_Skip;
    }

    const bool modifier_alone = code == WXK_SHIFT || code == WXK_CONTROL || code == WXK_RAW_CONTROL ||
                                code == WXK_ALT || code == WXK_WINDOWS_LEFT || code == WXK_WINDOWS_RIGHT ||
                                code == WXK_CAPITAL || code == WXK_NUMLOCK || code == WXK_SCROLL;
#ifdef __WXOSX__
    // Option alone leaves a menu open there, as it does a native one
    const bool alt_alone = false;
#else
    const bool alt_alone = code == WXK_ALT;
#endif
    const bool menu_key = code == WXK_WINDOWS_MENU || code == WXK_MENU;
    const bool shortcut = !modifier_alone && (key.GetModifiers() & ~wxMOD_SHIFT) != 0;
    if (alt_alone || menu_key || shortcut)
    {
        // The menu closes as Escape closes it and the key goes on, as if no menu had been open: a shortcut, a close of
        // the window, the menu key's own menu. Closing uninstalls this filter, which the event still goes on from, so
        // it stays installed until the event is done.
        m_keysTaken.erase(code);
        Install();
        active->CloseAllSubmenus();
        active->DismissWithNotify();
        DBG_COUNT_LOAD("GUI_MENU_CLOSED_BY_SHORTCUT");
        wxTheApp->CallAfter([]() { CustomMenuMouseFilter::Uninstall(); });
        return Event_Skip;
    }

    // The menu takes the press; an auto-repeat's release belongs to the first press
    if (!key.IsAutoRepeat())
        m_keysTaken.insert(code);

    // The key acts in the deepest open submenu, as the pointer's last menu does
    std::shared_ptr<CustomMenu> target = active;
    while (target->m_openSubmenu && target->m_openSubmenu->IsShown())
        target = target->m_openSubmenu;

    bool accelerator = false;
    if (code >= 'A' && code <= 'Z')
    {
        for (const CustomMenuItem &item : target->m_items)
        {
            if (item.accelerator == code && item.enabled && !item.isSeparator)
            {
                accelerator = true;
                break;
            }
        }
    }

    // The numeric keypad's arrows (Num Lock off) navigate as the arrow keys do
    int arrow = code;
    if (code == WXK_NUMPAD_UP)
        arrow = WXK_UP;
    else if (code == WXK_NUMPAD_DOWN)
        arrow = WXK_DOWN;
    else if (code == WXK_NUMPAD_LEFT)
        arrow = WXK_LEFT;
    else if (code == WXK_NUMPAD_RIGHT)
        arrow = WXK_RIGHT;
    if (arrow == WXK_UP || arrow == WXK_DOWN || arrow == WXK_LEFT || arrow == WXK_RIGHT)
    {
        // Moves the mark or opens or closes a submenu. Closing or opening a submenu may close the hierarchy and
        // uninstall this filter, so no member is touched after it.
        wxKeyEvent routed(wxEVT_KEY_DOWN, key);
        routed.m_keyCode = arrow;
        routed.SetEventObject(target.get());
        target->OnKeyDown(routed);
        return Event_Processed;
    }
    if (code == WXK_RETURN || code == WXK_NUMPAD_ENTER || accelerator)
    {
        // An item's action runs once this key event is done: it may show a modal dialog, and on Windows the char
        // hook runs inside the keyboard hook
        const std::weak_ptr<CustomMenu> weak_target = target;
        wxTheApp->CallAfter([weak_target, code]() { DeliverMenuKey(weak_target, code); });
        return Event_Processed;
    }

    // Letters with no item of theirs, digits, Delete, Backspace, Space, Tab, function keys, Shift or Ctrl alone and the
    // rest do nothing while the menu is open
    DBG_COUNT_LOAD("GUI_MENU_KEY_SWALLOWED");
    return Event_Processed;
}

void CustomMenuMouseFilter::DeliverMenuKey(const std::weak_ptr<CustomMenu> &target, int code)
{
    // The menu may have closed since the press
    const std::shared_ptr<CustomMenu> menu = target.lock();
    if (menu == nullptr || !menu->IsShown())
        return;
    wxKeyEvent routed(wxEVT_KEY_DOWN);
    routed.m_keyCode = code;
    routed.SetEventObject(menu.get());
    menu->OnKeyDown(routed);
}

int CustomMenuMouseFilter::FilterMenuKeyFollowUp(const wxKeyEvent &key, wxEventType type)
{
    // The release of a press the menu took is consumed, wherever the menu is now, so nothing behind it sees a release
    // without its press
    if (type == wxEVT_KEY_UP)
        return m_keysTaken.erase(key.GetKeyCode()) > 0 ? Event_Processed : Event_Skip;

    // A character whose press reached the filter at no earlier stage (an input method's text) is consumed while the
    // menu owns the keyboard
    const std::shared_ptr<CustomMenu> active = CustomMenu::s_activeContextMenu.lock();
    if (active == nullptr || !active->IsShown() || active->m_keysPassThrough ||
        (key.GetModifiers() & ~wxMOD_SHIFT) != 0)
        return Event_Skip;
    DBG_COUNT_LOAD("GUI_MENU_KEY_SWALLOWED");
    return Event_Processed;
}

int CustomMenuMouseFilter::FilterEvent(wxEvent &event)
{
    wxEventType type = event.GetEventType();
#ifdef __WXGTK__
    // The shown menu's pointer grab hands a press on another window of the application to the menu, and wx then
    // closes the menu with a focus loss before the press reaches this filter. The anchor's own press within its grace
    // leaves the menu open, as on the other platforms. An open submenu holds the grab, so wx closes that submenu
    // alone: a press outside the whole hierarchy closes the root with its submenus and its notification, as a press
    // outside that reaches this filter does, while a press on a parent menu closes the submenu alone. Every other
    // focus loss goes on.
    if (type == wxEVT_KILL_FOCUS)
    {
        const std::shared_ptr<CustomMenu> activeMenu = CustomMenu::s_activeContextMenu.lock();
        const CustomMenu *lost = dynamic_cast<const CustomMenu *>(event.GetEventObject());
        bool in_hierarchy = false;
        for (const CustomMenu *menu = lost; activeMenu != nullptr && menu != nullptr; menu = menu->m_parentMenu)
        {
            if (menu == activeMenu.get())
            {
                in_hierarchy = true;
                break;
            }
        }
        if (!in_hierarchy || !activeMenu->IsShown())
            return Event_Skip;
        const wxPoint screenPt = wxGetMousePosition();
        if (wxGetMouseState().LeftIsDown() && activeMenu->IsAnchorPressInGrace(screenPt))
        {
            if (activeMenu->m_anchorPressIgnored)
                activeMenu->m_anchorPressIgnored();
            return Event_Processed;
        }
        if (lost != activeMenu.get() && !CustomMenu::ActiveMenuContainsPoint(screenPt))
        {
            // Closing uninstalls this filter, which the event still goes on from, so it stays installed until then.
            // The root's dismissal records a left press on its anchor.
            Install();
            activeMenu->CloseAllSubmenus();
            activeMenu->DismissWithNotify();
            DBG_COUNT_LOAD("GUI_MENU_CLOSED_BY_OUTSIDE_PRESS");
            wxTheApp->CallAfter([]() { CustomMenuMouseFilter::Uninstall(); });
            return Event_Processed;
        }
        return Event_Skip;
    }
#endif
#ifdef __WXOSX__
    // A menu bar command, which is how a key equivalent such as Cmd+S arrives (no key event reaches this filter), closes
    // the shown menu and goes on. A drawn menu's own item hides its menu before it sends a command, from no menu bar.
    if (type == wxEVT_MENU)
    {
        const std::shared_ptr<CustomMenu> active = CustomMenu::s_activeContextMenu.lock();
        const wxMenu *source = dynamic_cast<const wxMenu *>(event.GetEventObject());
        if (active != nullptr && active->IsShown() && source != nullptr && source->GetMenuBar() != nullptr)
        {
            // Closing uninstalls this filter, which the event still goes on from, so it stays installed until then
            Install();
            active->CloseAllSubmenus();
            active->DismissWithNotify();
            DBG_COUNT_LOAD("GUI_MENU_CLOSED_BY_SHORTCUT");
            wxTheApp->CallAfter([]() { CustomMenuMouseFilter::Uninstall(); });
        }
        return Event_Skip;
    }
#endif
    // Escape with no modifier or with Shift only closes the shown menu, or else the shown combo list, and is consumed,
    // so neither the focused control nor a dialog or page under the popup sees it (a dialog closes on Escape whatever
    // the modifiers). Escape with Ctrl, Alt or Cmd is a shortcut. The filter sees the char hook first, before any
    // handler; a consumed char hook is followed by no key down on any platform. A key down is acted on for a press
    // that sent no char hook (Windows sends none while a window has the mouse capture) and for the key event the
    // combo list passes on from GTK. Closing may uninstall this filter, so no member is touched after it.
    // Any other press goes to the shown menu's keyboard handling at the same first stage, and so do the character and
    // the release that follow a press it did not consume.
    if (type == wxEVT_CHAR_HOOK || type == wxEVT_KEY_DOWN)
    {
        const wxKeyEvent *key = dynamic_cast<const wxKeyEvent *>(&event);
        if (key != nullptr && key->GetKeyCode() == WXK_ESCAPE && (key->GetModifiers() & ~wxMOD_SHIFT) == wxMOD_NONE &&
            CloseShownPopupOnEscape())
            return Event_Processed;
        return key != nullptr ? FilterMenuKeyPress(*key) : Event_Skip;
    }
    if (type == wxEVT_CHAR || type == wxEVT_KEY_UP)
    {
        const wxKeyEvent *key = dynamic_cast<const wxKeyEvent *>(&event);
        return key != nullptr ? FilterMenuKeyFollowUp(*key, type) : Event_Skip;
    }
    // A menu item acts on the release, as a native menu's does: the press only marks it, so the menu
    // never closes while the button is still held over whatever lies under it (a held button there
    // drags the 3D view's camera, and a release there clicks a sidebar section header)
    if (type == wxEVT_LEFT_UP)
    {
        const bool pressed_in_menu = m_left_pressed_in_menu;
        m_left_pressed_in_menu = false;
        auto activeMenu = CustomMenu::s_activeContextMenu.lock();
        const wxPoint screenPt = wxGetMousePosition();
        if (activeMenu && activeMenu->IsShown() && CustomMenu::ActiveMenuContainsPoint(screenPt))
        {
            CustomMenu::HandleClickInMenuHierarchy(screenPt, true);
            return Event_Processed;
        }
        // The release of a press the menu took belongs to the menu, wherever it lands
        return pressed_in_menu ? Event_Processed : Event_Skip;
    }
    // Only presses act on a menu. The second press of a double-click arrives as a double-click event instead of a
    // press and is a press like any other.
    const bool double_click = type == wxEVT_LEFT_DCLICK || type == wxEVT_RIGHT_DCLICK || type == wxEVT_MIDDLE_DCLICK;
    if (type != wxEVT_LEFT_DOWN && type != wxEVT_RIGHT_DOWN && type != wxEVT_MIDDLE_DOWN && !double_click)
    {
        return Event_Skip; // Let other handlers process
    }
    const bool left_press = type == wxEVT_LEFT_DOWN || type == wxEVT_LEFT_DCLICK;

    // Get mouse position in screen coordinates
    wxMouseEvent *mouseEvt = dynamic_cast<wxMouseEvent *>(&event);
    if (!mouseEvt)
    {
        return Event_Skip;
    }

    // wxGTK sends one physical press both as a press and as a double-click when it cannot see the double-click
    // coming; both carry the press's time stamp, and the press was already acted on
    const long press_stamp = mouseEvt->GetTimestamp();
    const int press_button = mouseEvt->GetButton();
    if (double_click && press_stamp != 0 && press_stamp == m_lastPressStamp && press_button == m_lastPressButton)
    {
        DBG_COUNT_LOAD("GUI_MENU_DUPLICATE_PRESS_IGNORED");
        return Event_Skip;
    }
    m_lastPressStamp = press_stamp;
    m_lastPressButton = press_button;

    // A new press: a release that never came (let go outside the application) is not waited for
    m_left_pressed_in_menu = false;

    // Check if there's an active context menu
    auto activeMenu = CustomMenu::s_activeContextMenu.lock();
    if (!activeMenu || !activeMenu->IsShown())
    {
        return Event_Skip;
    }

    wxPoint screenPt = wxGetMousePosition();

    // Check if click is inside the menu hierarchy
    if (!CustomMenu::ActiveMenuContainsPoint(screenPt))
    {
        // A left press on the menu's anchor within its grace leaves the menu open and goes on to the anchor.
        // The filter acts on each press once, so the notification runs once per press.
        if (left_press && activeMenu->IsAnchorPressInGrace(screenPt))
        {
            if (activeMenu->m_anchorPressIgnored)
                activeMenu->m_anchorPressIgnored();
            return Event_Skip;
        }
        // Ignore an outside-click within the show grace window. Under seamless /
        // virtualized compositors the press that opened the menu (landing on the menu-bar item,
        // i.e. outside the popup) can reach this filter while the menu is already active and would
        // dismiss it instantly. A real click-outside arrives well after the grace window.
        if (activeMenu->is_in_show_grace())
            return Event_Skip;
        // A left press on the anchor tells it the press closed its menu, so it does not act on the press as well
        if (left_press)
            activeMenu->NoteAnchorPressClose(screenPt);
        // The press outside closes the menu with its submenus and its notification, which the menu's owner and the
        // menu bar wait for. Closing uninstalls this filter, which the event still goes on from, so it stays
        // installed until the event is done. The press goes on to the window under it.
        Install();
        activeMenu->CloseAllSubmenus();
        activeMenu->DismissWithNotify();
        DBG_COUNT_LOAD("GUI_MENU_CLOSED_BY_OUTSIDE_PRESS");
        wxTheApp->CallAfter([]() { CustomMenuMouseFilter::Uninstall(); });
        return Event_Skip;
    }

    // Click is inside menu hierarchy - handle it directly since popup doesn't receive mouse events
    if (left_press)
    {
        // The press marks the item under it (a submenu item opens its submenu at once); the release
        // acts on it
        CustomMenu::HandleClickInMenuHierarchy(screenPt, false);
        m_left_pressed_in_menu = true;
#ifdef __WXOSX__
        // A press makes the clicked panel the key window before it reaches this filter, and no view in it takes keys
        if (activeMenu->IsShown())
            activeMenu->RaiseRootOwner();
#endif
        // Return Event_Processed to prevent wxPopupTransientWindow from dismissing submenus
        return Event_Processed;
    }
#ifdef __WXOSX__
    // A right or middle press inside the menu makes its panel the key window too
    if (activeMenu->IsShown())
        activeMenu->RaiseRootOwner();
#endif

    return Event_Skip;
}

// ============================================================================
// CustomMenu static methods
// ============================================================================

void CustomMenu::DismissActiveContextMenu()
{
    if (auto activeMenu = s_activeContextMenu.lock())
    {
        // Close any submenus first
        activeMenu->CloseAllSubmenus();

        // Hide immediately
        activeMenu->Hide();

        // Note: an explicit Dismiss() does NOT call OnDismiss() (only the framework's
        // focus-loss path does). Consumer cleanup and the self-reference release happen via
        // OnDismiss()/NotifyDismissed() on the normal dismissal paths, or the destructor net.
        activeMenu->Dismiss();
    }
    s_activeContextMenu.reset();
}

bool CustomMenu::CloseActiveMenuOnEscape()
{
    const std::shared_ptr<CustomMenu> active = s_activeContextMenu.lock();
    if (active == nullptr || !active->IsShown())
        return false;
    // The whole hierarchy closes, submenus first. DismissAndNotify() runs OnDismiss(): the dismiss callback, the menu
    // bar's notification, the mouse filter's release and the release of a menu kept alive by KeepAliveUntilDismissed()
    active->CloseAllSubmenus();
    active->DismissAndNotify();
    DBG_COUNT_LOAD("GUI_MENU_CLOSED_BY_ESCAPE");
    return true;
}

void CustomMenu::SetAsActiveContextMenu()
{
    // Only root menus (no parent) should be set as active context menu
    if (!m_parentMenu && m_selfRef)
    {
        s_activeContextMenu = m_selfRef;
    }
}

void CustomMenu::SetAsActiveContextMenu(std::shared_ptr<CustomMenu> menuPtr)
{
    // For menu bar menus that don't use m_selfRef - track via external shared_ptr
    if (!m_parentMenu && menuPtr)
    {
        s_activeContextMenu = menuPtr;
    }
}

void CustomMenu::StartSubmenuTimer(CustomMenu *menu, int itemIndex)
{
    auto *timer = GetSubmenuTimer();
    timer->Stop();
    timer->SetTarget(menu, itemIndex);
    timer->StartOnce(SUBMENU_DELAY_MS);
}

void CustomMenu::StopSubmenuTimer()
{
    auto *timer = GetSubmenuTimer();
    timer->Stop();
    timer->ClearTarget();
}

void CustomMenu::CleanupAllMenus()
{
    // Stop the static timer
    auto *timer = GetSubmenuTimer();
    timer->Stop();
    timer->ClearTarget();

    // Remove menus from their parents to prevent double-delete
    // wxWidgets parent-child ownership conflicts with shared_ptr ownership
    // By removing from parent, wxWidgets won't auto-delete via DestroyChildren()
    // The shared_ptr will handle proper deletion
    for (auto *menu : s_boundMenus)
    {
        if (wxWindow *parent = menu->GetParent())
        {
            parent->RemoveChild(menu);
        }

        // Also unbind app events
        if (wxTheApp)
        {
            wxTheApp->Unbind(wxEVT_ACTIVATE_APP, &CustomMenu::OnAppActivate, menu);
        }
    }
    s_boundMenus.clear();

    // Clear active context menu
    s_activeContextMenu.reset();
}

bool CustomMenu::ContainsPoint(const wxPoint &screenPt) const
{
    if (!IsShown())
    {
        return false;
    }

    wxRect menuRect = GetScreenRect();
    if (menuRect.Contains(screenPt))
    {
        return true;
    }

    // Check open submenu recursively
    if (m_openSubmenu && m_openSubmenu->ContainsPoint(screenPt))
    {
        return true;
    }

    return false;
}

bool CustomMenu::ActiveMenuContainsPoint(const wxPoint &screenPt)
{
    if (auto activeMenu = s_activeContextMenu.lock())
    {
        return activeMenu->ContainsPoint(screenPt);
    }
    return false;
}

void CustomMenu::HandleClickInMenuHierarchy(const wxPoint &screenPt, bool release)
{
    auto activeMenu = s_activeContextMenu.lock();
    if (!activeMenu)
    {
        return;
    }

    // The open menus of the chain and their rectangles on the screen, outermost first
    std::vector<CustomMenu *> chain;
    std::vector<MenuRect> rects;
    for (CustomMenu *current = activeMenu.get(); current != nullptr; current = current->m_openSubmenu.get())
    {
        const wxRect menuRect = current->GetScreenRect();
        chain.push_back(current);
        rects.push_back({menuRect.x, menuRect.y, menuRect.width, menuRect.height});
    }
    const int taker = menu_chain_at(rects, screenPt.x, screenPt.y);
    if (taker < 0)
    {
        return;
    }
    CustomMenu *targetMenu = chain[taker];

    // Convert screen point to local coordinates for hit testing
    wxPoint localPt = targetMenu->ScreenToClient(screenPt);
    int index = targetMenu->HitTest(localPt);
    if (index < 0)
    {
        return;
    }

    // Update hover state
    targetMenu->m_hoverIndex = index;
    targetMenu->Refresh();

    // Handle the click
    if (targetMenu->m_items[index].submenu && targetMenu->m_items[index].enabled)
    {
        // Submenu item - open it on the press; the release leaves it open
        if (release)
            return;
        targetMenu->StopSubmenuTimer();
        targetMenu->m_pendingSubmenuIndex = -1;
        targetMenu->m_submenuClickLock = true; // Prevent close timer after click
        targetMenu->OpenSubmenu(index);
    }
    else if (release && targetMenu->m_items[index].enabled && !targetMenu->m_items[index].isSeparator)
    {
        // Regular item - activate it on the release
        targetMenu->ActivateItem(index);
    }
}

#ifdef PREFLIGHT_TEST_HOOKS
std::vector<CustomMenu::DrawnMenu> CustomMenu::DrawnChain() const
{
    std::vector<DrawnMenu> chain;
    // A menu is created when it first opens, and wx reports a window not yet created as shown
    for (const CustomMenu *menu = this; menu != nullptr && menu->GetHandle() != nullptr && menu->IsShown();
         menu = menu->m_openSubmenu.get())
    {
        DrawnMenu drawn;
        drawn.rect = menu->GetScreenRect();
        for (int i = 0; i < (int) menu->m_items.size(); ++i)
        {
            const CustomMenuItem &item = menu->m_items[i];
            if (item.isSeparator)
                continue;
            if (i == menu->m_hoverIndex)
                drawn.marked = (int) drawn.items.size();
            wxRect rect = menu->GetItemRect(i);
            rect.SetPosition(menu->ClientToScreen(rect.GetPosition()));
            drawn.items.push_back({item.displayLabel, rect, item.submenu != nullptr});
        }
        chain.push_back(std::move(drawn));
    }
    return chain;
}
#endif

#ifdef __WXOSX__
void CustomMenu::RaiseRootOwner()
{
    CustomMenu *root = this;
    while (root->m_parentMenu)
        root = root->m_parentMenu;
    wxWindow *owner = root->GetParent() ? wxGetTopLevelParent(root->GetParent()) : nullptr;
    if (owner != nullptr && dynamic_cast<wxPopupWindow *>(owner) == nullptr)
        owner->Raise();
}
#endif

CustomMenu::CustomMenu()
{
    // Nothing to initialize - static timer is used
}

CustomMenu::CustomMenu(wxWindow *parent)
{
    Create(parent);
}

CustomMenu::~CustomMenu()
{
#ifdef __WXGTK__
    // The GLib callback holds this menu's address, so its source ends before the menu does
    StopPointerPoll();
#endif
    // The submenu timer holds a menu's address too. Every menu, a submenu included, stops it here when it is the
    // target. A menu freed before the timer is made or after it is gone leaves it alone.
    if (s_submenuTimerAlive && GetSubmenuTimer()->Target() == this)
    {
        GetSubmenuTimer()->Stop();
        GetSubmenuTimer()->ClearTarget();
        DBG_COUNT_LOAD("GUI_MENU_TIMER_STOPPED_ON_DESTROY");
    }
    // Do not call m_selfRef.reset() here.
    // If we're being deleted via wxWidgets (delete), calling reset() would cause
    // the shared_ptr to try to delete us again. Let the member be destroyed normally.
    // The fix is in Create() where we use top-level parent to avoid auto-deletion.

    // Remove from bound menus tracking
    s_boundMenus.erase(this);

    // Clear submenu relationships to prevent dangling pointers
    for (auto &item : m_items)
    {
        if (item.submenu)
        {
            item.submenu->m_parentMenu = nullptr;
        }
    }

    if (m_openSubmenu)
    {
        m_openSubmenu->m_parentMenu = nullptr;
        m_openSubmenu.reset();
    }

    // If we were never properly dismissed, clean up the mouse filter
    if (!m_parentMenu)
    {
        auto activeMenu = s_activeContextMenu.lock();
        if (activeMenu.get() == this)
        {
            s_activeContextMenu.reset();
            CustomMenuMouseFilter::Uninstall();
        }
    }

    // Final safety net. If we are torn down without OnDismiss() or item activation
    // ever notifying, fire the dismiss callback directly so consumer cleanup still runs exactly
    // once. Skipped during shutdown - the event loop is gone and a leak then is harmless.
    if (!m_dismissNotified && m_dismissCallback && wxTheApp && wxTheApp->IsMainLoopRunning())
    {
        m_dismissNotified = true;
        m_dismissCallback();
    }
}

void CustomMenu::Create(wxWindow *parent)
{
    // Don't recreate if already created
    if (GetHandle())
        return;

    wxPopupTransientWindow::Create(parent, wxBORDER_NONE | wxPOPUP_WINDOW);
    SetBackgroundStyle(wxBG_STYLE_PAINT);

    // Explicitly bind mouse events (in addition to event table) for reliable event handling
    Bind(wxEVT_LEFT_DOWN, &CustomMenu::OnMouseDown, this);
    Bind(wxEVT_LEFT_UP, &CustomMenu::OnMouseUp, this);

    // Track this menu for app event cleanup during shutdown
    s_boundMenus.insert(this);

    // Close menu when app loses focus (Windows doesn't do this automatically for popups)
    wxTheApp->Bind(wxEVT_ACTIVATE_APP, &CustomMenu::OnAppActivate, this);
}

void CustomMenu::Append(int id, const wxString &label, const wxString & /*help*/, wxItemKind kind)
{
    bool checkable = (kind == wxITEM_CHECK || kind == wxITEM_RADIO);
    m_items.emplace_back(id, label, wxBitmapBundle(), true, checkable, false);
}

void CustomMenu::Append(int id, const wxString &label, const wxBitmapBundle &icon, const wxString & /*help*/,
                        wxItemKind kind)
{
    bool checkable = (kind == wxITEM_CHECK || kind == wxITEM_RADIO);
    m_items.emplace_back(id, label, icon, true, checkable, false);
}

void CustomMenu::AppendSeparator()
{
    m_items.push_back(CustomMenuItem::Separator());
}

void CustomMenu::AppendSubMenu(std::shared_ptr<CustomMenu> submenu, const wxString &label, const wxBitmapBundle &icon)
{
    m_items.emplace_back(wxID_ANY, label, submenu, icon);
}

void CustomMenu::Prepend(int id, const wxString &label, const wxBitmapBundle &icon)
{
    m_items.emplace(m_items.begin(), id, label, icon);
}

void CustomMenu::PrependSeparator()
{
    m_items.insert(m_items.begin(), CustomMenuItem::Separator());
}

void CustomMenu::PrependSubMenu(std::shared_ptr<CustomMenu> submenu, const wxString &label, const wxBitmapBundle &icon)
{
    m_items.emplace(m_items.begin(), wxID_ANY, label, submenu, icon);
}

void CustomMenu::SetCallback(int id, std::function<void()> callback)
{
    if (auto *item = FindItemById(id))
    {
        item->callback = std::move(callback);
    }
}

void CustomMenu::RefreshFromSource()
{
    if (m_sourceMenu == nullptr)
        return;
    // The items' conditions are the wxEVT_UPDATE_UI handlers bound where the items were appended;
    // UpdateUI asks them and stores the answers on the wxMenu's items
    m_sourceMenu->UpdateUI(m_updateHandler);
    for (CustomMenuItem &item : m_items)
    {
        if (item.isSeparator)
            continue;
        if (const wxMenuItem *source = m_sourceMenu->FindItem(item.id))
        {
            item.enabled = source->IsEnabled();
            if (item.checkable)
                item.checked = source->IsChecked();
        }
    }
}

void CustomMenu::Enable(int id, bool enable)
{
    if (auto *item = FindItemById(id))
    {
        item->enabled = enable;
    }
}

bool CustomMenu::IsEnabled(int id) const
{
    if (const auto *item = FindItemById(id))
    {
        return item->enabled;
    }
    return false;
}

void CustomMenu::Check(int id, bool check)
{
    if (auto *item = FindItemById(id))
    {
        item->checked = check;
    }
}

bool CustomMenu::IsChecked(int id) const
{
    if (const auto *item = FindItemById(id))
    {
        return item->checked;
    }
    return false;
}

CustomMenuItem *CustomMenu::FindItemById(int id)
{
    for (auto &item : m_items)
    {
        if (item.id == id)
            return &item;
    }
    return nullptr;
}

const CustomMenuItem *CustomMenu::FindItemById(int id) const
{
    for (const auto &item : m_items)
    {
        if (item.id == id)
            return &item;
    }
    return nullptr;
}

void CustomMenu::CalculateSize()
{
    // Get DPI scale factor for proper high-DPI rendering
#ifdef __APPLE__
    // On macOS, wxWidgets operates in logical (point) coordinates.
    // GetContentScaleFactor() returns the Retina backing scale (2.0), which is
    // not a DPI scale; the framework handles Retina transparently.
    m_dpiScale = 1.0;
#else
    // Try multiple methods to get reliable DPI scale
    m_dpiScale = GetContentScaleFactor();

    // If GetContentScaleFactor returns 1.0, try getting scale from the display
    // This handles cases where popup DPI context isn't established yet
    if (m_dpiScale <= 1.0)
    {
        wxPoint pos = GetPosition();
        int displayIndex = wxDisplay::GetFromPoint(pos);
        if (displayIndex == wxNOT_FOUND)
            displayIndex = wxDisplay::GetFromWindow(GetParent());
        if (displayIndex == wxNOT_FOUND)
            displayIndex = 0;

        if (displayIndex >= 0 && displayIndex < static_cast<int>(wxDisplay::GetCount()))
        {
            wxDisplay display(displayIndex);
            m_dpiScale = display.GetScaleFactor();
        }
    }

    if (m_dpiScale < 1.0)
        m_dpiScale = 1.0; // Safety: never scale down
#endif

    // Calculate all DPI-scaled values upfront
    m_scaledPadding = static_cast<int>(m_padding * m_dpiScale);
    m_scaledIconPadding = static_cast<int>(m_iconPadding * m_dpiScale);
#ifdef __linux__
    // Square corners on labwc - its XWayland ignores X11 shape clipping
    m_scaledCornerRadius = IsLabwcCompositor() ? 0 : static_cast<int>(m_cornerRadius * m_dpiScale);
#else
    m_scaledCornerRadius = static_cast<int>(m_cornerRadius * m_dpiScale);
#endif
    m_scaledIconSize = static_cast<int>(20 * m_dpiScale);
    m_scaledIndent = static_cast<int>(10 * m_dpiScale);
    m_scaledShortcutGap = static_cast<int>(20 * m_dpiScale);
    m_scaledSubmenuArrow = static_cast<int>(20 * m_dpiScale);
    m_scaledSmallGap = static_cast<int>(5 * m_dpiScale);
    m_scaledMinWidth = static_cast<int>(160 * m_dpiScale);
    m_scaledArrowSize = static_cast<int>(6 * m_dpiScale);
    m_scaledCheckSize = static_cast<int>(10 * m_dpiScale);
    m_scaledHoverDeflateX = static_cast<int>(4 * m_dpiScale);
    m_scaledHoverDeflateY = static_cast<int>(1 * m_dpiScale);
    m_scaledHoverRadius = static_cast<int>(4 * m_dpiScale);
    m_scaledSubmenuGap = static_cast<int>(4 * m_dpiScale);

    // Use DC from this window (popup) to get correct DPI-scaled text measurements
    // This works because SetPosition() was called before CalculateSize() to establish DPI context
    wxClientDC dc(this);
    dc.SetFont(GetFont().IsOk() ? GetFont() : wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT));

    // Item height uses scaled padding (font already scales with DPI)
    m_itemHeight = dc.GetCharHeight() + m_scaledPadding * 2;
    m_separatorHeight = static_cast<int>(9 * m_dpiScale); // 1px line + 4px padding each side
    m_iconWidth = 0;
    m_shortcutWidth = 0;

    int maxLabelWidth = 0;

    // First pass: determine icon presence and max widths
    bool hasIcons = false;
    bool hasCheckable = false;
    bool hasSubmenus = false;

    for (const auto &item : m_items)
    {
        if (item.isSeparator)
            continue;

        if (item.icon.IsOk())
            hasIcons = true;

        if (item.checkable)
            hasCheckable = true;

        if (item.submenu)
            hasSubmenus = true;

        wxSize labelSize = dc.GetTextExtent(item.displayLabel);
        maxLabelWidth = std::max(maxLabelWidth, labelSize.x);

        if (!item.shortcut.empty())
        {
            wxSize shortcutSize = dc.GetTextExtent(item.shortcut);
            m_shortcutWidth = std::max(m_shortcutWidth, shortcutSize.x);
        }
    }

    // Icon column width (includes checkmarks if needed) - scaled
    if (hasIcons || hasCheckable)
    {
        m_iconWidth = m_scaledIconSize + m_scaledIconPadding * 2;
    }

    // Calculate total width using scaled values
    m_totalWidth = m_scaledPadding;                                 // Left padding
    m_totalWidth += m_iconWidth > 0 ? m_iconWidth : m_scaledIndent; // Icon/check column or small indent
    m_totalWidth += maxLabelWidth;                                  // Label (already scaled by font)
    if (m_shortcutWidth > 0)
    {
        m_totalWidth += m_scaledShortcutGap; // Gap before shortcut
        m_totalWidth += m_shortcutWidth;     // Shortcut (already scaled by font)
    }
    if (hasSubmenus)
    {
        m_totalWidth += m_scaledSubmenuArrow; // Submenu arrow space
    }
    m_totalWidth += m_scaledSmallGap; // Small gap after content
    m_totalWidth += m_scaledPadding;  // Right padding

    // Minimum width (scaled)
    m_totalWidth = std::max(m_totalWidth, m_scaledMinWidth);

    // Calculate total height using scaled padding
    m_totalHeight = m_scaledPadding; // Top padding
    for (const auto &item : m_items)
    {
        m_totalHeight += item.isSeparator ? m_separatorHeight : m_itemHeight;
    }
    m_totalHeight += m_scaledPadding; // Bottom padding

    SetSize(m_totalWidth, m_totalHeight);

#ifdef _WIN32
    // Set rounded window region using scaled corner radius
    HWND hwnd = GetHWND();
    if (hwnd)
    {
        HRGN hrgn = CreateRoundRectRgn(0, 0, m_totalWidth + 1, m_totalHeight + 1, m_scaledCornerRadius * 2,
                                       m_scaledCornerRadius * 2);
        SetWindowRgn(hwnd, hrgn, TRUE);
        // Note: Windows takes ownership of the region, don't delete it
    }
#elif defined(__APPLE__)
    // On macOS, make the window non-opaque with a clear background
    // and set the content view's layer corner radius so the background fill
    // is clipped to the rounded shape (equivalent to Windows' SetWindowRgn).
    mac_set_window_transparent(GetHandle());
    mac_set_view_corner_radius(GetHandle(), m_scaledCornerRadius);
#endif
}

void CustomMenu::ShowAt(const wxPoint &pos, wxWindow *parent)
{
    // If this is a root context menu (not a submenu), dismiss any existing active context menu
    if (!m_parentMenu)
    {
        DismissActiveContextMenu();
    }

    if (parent)
    {
        m_eventHandler = parent;
        if (!GetParent())
            Create(parent);
    }

    // A menu shown again starts with no mark: an item picked by its letter or by Enter leaves the menu without the
    // dismissal that clears it
    m_hoverIndex = -1;

    // Set the position before the size, to establish the DPI context
    // Under Per-Monitor v2 DPI awareness, the popup's DPI context is determined
    // by its position on screen. Calculating size before positioning can result
    // in measurements based on the wrong DPI.
    SetPosition(pos);

    RefreshFromSource();
    CalculateSize();

    // Adjust position to stay on screen
    wxPoint finalPos = pos;

    // Validate display - use display from point, or fall back to primary display
    int displayIndex = wxDisplay::GetFromPoint(pos);
    if (displayIndex == wxNOT_FOUND)
    {
        // Invalid position, use primary display
        displayIndex = 0;
    }

    if (displayIndex >= 0 && displayIndex < (int) wxDisplay::GetCount())
    {
        wxDisplay display(displayIndex);
        wxRect screenRect = display.GetClientArea();

        if (finalPos.x + m_totalWidth > screenRect.GetRight())
            finalPos.x = screenRect.GetRight() - m_totalWidth;
        if (finalPos.x < screenRect.GetLeft())
            finalPos.x = screenRect.GetLeft();

        if (finalPos.y + m_totalHeight > screenRect.GetBottom())
            finalPos.y = screenRect.GetBottom() - m_totalHeight;
        if (finalPos.y < screenRect.GetTop())
            finalPos.y = screenRect.GetTop();
    }

    SetPosition(finalPos);
    // Each show is notified once on its dismissal; a menu bar menu and a submenu are shown again and again
    m_dismissNotified = false;
#ifdef __APPLE__
    // On macOS, wxPopupTransientWindow::Popup() installs Cocoa event
    // tracking that steals focus and doesn't release it on dismiss, blocking
    // left-click events. Bypass it entirely: Show()+Raise() is enough since
    // our CustomMenuMouseFilter handles click-outside-to-dismiss.
    Show(true);
    Raise();
    // Showing makes the panel the key window, and no view in it takes keys: the window the menu was opened in takes
    // the keyboard back, so its focused control keeps its typing and Escape reaches the key filter. The panel stays
    // above it at its popup level. A submenu does the same for the window of its root menu.
    if (IsShown())
        RaiseRootOwner();
#else
    Popup();
#endif

#ifdef __WXGTK__
    // Popup() takes GTK's grab in the window group of the window the menu was opened in, and GTK then hands that
    // window's keys to the menu, where no wx window receives them, and ignores a close of that window. In a window
    // group of its own the menu keeps its grab for its own events, and the owner window's keys reach the owner's
    // focused control and the key filter, and its close is delivered. A submenu gets a group of its own too.
    if (IsShown())
    {
        GtkWidget *popup = static_cast<GtkWidget *>(GetHandle());
        bool alone = false;
        if (popup != nullptr && GTK_IS_WINDOW(popup) && gtk_window_has_group(GTK_WINDOW(popup)))
        {
            // A submenu joins its parent's group when it is created on it; only a group holding this menu alone is
            // its own
            GList *windows = gtk_window_group_list_windows(gtk_window_get_group(GTK_WINDOW(popup)));
            alone = windows != nullptr && windows->next == nullptr && windows->data == popup;
            g_list_free(windows);
        }
        if (popup != nullptr && GTK_IS_WINDOW(popup) && !alone)
        {
            gtk_grab_remove(popup);
            GtkWindowGroup *group = gtk_window_group_new();
            gtk_window_group_add_window(group, GTK_WINDOW(popup));
            g_object_unref(group);
            gtk_grab_add(popup);
        }
    }

    // On Linux/GTK3, clip the popup to a rounded rect using a cairo region.
    // Must be applied after Popup() because the GDK window isn't realized until then.
    // Skip when corner radius is 0 (labwc) since shape clipping won't work anyway.
    if (m_scaledCornerRadius > 0)
    {
        GtkWidget *widget = static_cast<GtkWidget *>(GetHandle());
        GdkWindow *gdkWin = widget ? gtk_widget_get_window(widget) : nullptr;
        if (gdkWin)
        {
            cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_A1, m_totalWidth, m_totalHeight);
            cairo_t *cr = cairo_create(surf);

            // Draw a rounded rectangle path
            double r = m_scaledCornerRadius;
            double w = m_totalWidth;
            double h = m_totalHeight;
            cairo_new_sub_path(cr);
            cairo_arc(cr, w - r, r, r, -M_PI / 2.0, 0);
            cairo_arc(cr, w - r, h - r, r, 0, M_PI / 2.0);
            cairo_arc(cr, r, h - r, r, M_PI / 2.0, M_PI);
            cairo_arc(cr, r, r, r, M_PI, 3.0 * M_PI / 2.0);
            cairo_close_path(cr);
            cairo_set_source_rgba(cr, 1, 1, 1, 1);
            cairo_fill(cr);

            cairo_region_t *region = gdk_cairo_region_create_from_surface(surf);
            gdk_window_shape_combine_region(gdkWin, region, 0, 0);

            cairo_region_destroy(region);
            cairo_destroy(cr);
            cairo_surface_destroy(surf);
        }
    }
#endif

    // If this is a root context menu, register it as active so it can be dismissed later
    if (!m_parentMenu)
    {
        SetAsActiveContextMenu();
        // Install mouse filter to catch clicks outside menu
        CustomMenuMouseFilter::Install();
#ifdef __WXGTK__
        // The pointer where the menu opened counts as seen, so the poll acts only once it moves
        m_pointerPolledAt = wxGetMousePosition();
        m_pointerPolledMenu = this;
        StopPointerPoll();
        m_pointerPollSource = g_timeout_add(POINTER_POLL_MS, &CustomMenu::PollPointerSource, this);
#endif
    }

    // Mark the show time so spurious dismiss triggers fired by the act of opening (seamless /
    // virtualized compositors deliver a stray app-deactivate or outside-click) can be ignored
    // during a short grace window. See is_in_show_grace().
    m_shown_at = std::chrono::steady_clock::now();
}

void CustomMenu::SetAnchor(wxWindow *anchor, int grace_ms, std::function<void()> on_press_ignored)
{
    m_anchor = anchor;
    m_anchorGraceMs = grace_ms;
    m_anchorPressIgnored = std::move(on_press_ignored);
}

bool CustomMenu::IsAnchorPressInGrace(const wxPoint &screenPt) const
{
    wxWindow *anchor = m_anchor.get();
    if (anchor == nullptr || m_anchorGraceMs <= 0 || !IsShown() || !anchor->IsShownOnScreen())
        return false;
    if (std::chrono::steady_clock::now() - m_shown_at >= std::chrono::milliseconds(m_anchorGraceMs))
        return false;
    // The anchor's rectangle at the time of the press
    return anchor->GetScreenRect().Contains(screenPt);
}

const wxWindow *CustomMenu::s_anchorPressClosedAnchor = nullptr;
std::chrono::steady_clock::time_point CustomMenu::s_anchorPressClosedAt{};

void CustomMenu::NoteAnchorPressClose(const wxPoint &screenPt) const
{
    wxWindow *anchor = m_anchor.get();
    if (anchor == nullptr || !anchor->IsShownOnScreen() || !anchor->GetScreenRect().Contains(screenPt))
        return;
    s_anchorPressClosedAnchor = anchor;
    s_anchorPressClosedAt = std::chrono::steady_clock::now();
}

bool CustomMenu::TakeAnchorPressClose(const wxWindow *anchor)
{
    if (anchor == nullptr || anchor != s_anchorPressClosedAnchor)
        return false;
    s_anchorPressClosedAnchor = nullptr;
    return std::chrono::steady_clock::now() - s_anchorPressClosedAt < std::chrono::milliseconds(ANCHOR_PRESS_CLOSE_MS);
}

#ifdef __WXMSW__
void CustomMenu::MSWDismissUnfocusedPopup()
{
    // Called for a button press or a focus change in another window, before that window handles the message: a
    // held left button over the anchor within the grace is the anchor's press (and any focus change it causes)
    if (wxGetMouseState().LeftIsDown() && IsAnchorPressInGrace(wxGetMousePosition()))
        return;
    const bool was_shown = IsShown();
    wxPopupTransientWindow::MSWDismissUnfocusedPopup();
    // A press of the primary button on the anchor that closed the menu tells the anchor so. The key state of the
    // message being handled holds the press even when the button is already up. With the buttons swapped the primary
    // button is the right one.
    const int primary = ::GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
    if (was_shown && !IsShown() && (::GetKeyState(primary) & 0x8000) != 0)
        NoteAnchorPressClose(wxGetMousePosition());
}
#endif

bool CustomMenu::is_in_show_grace() const
{
    // ~150 ms: long enough to swallow the same-event spurious dismiss the compositor delivers when
    // the popup opens, far shorter than a deliberate human click-to-dismiss, so native behavior is
    // unchanged.
    return IsShown() && (std::chrono::steady_clock::now() - m_shown_at) < std::chrono::milliseconds(150);
}

void CustomMenu::ShowBelow(wxWindow *anchor)
{
    if (!anchor || !anchor->GetHandle())
        return;

    wxPoint pos = anchor->ClientToScreen(wxPoint(0, anchor->GetSize().y));

    // Validate position
    if (pos.x < -10000 || pos.x > 100000 || pos.y < -10000 || pos.y > 100000)
        return;

    ShowAt(pos, anchor);
}

std::shared_ptr<CustomMenu> CustomMenu::FromWxMenu(wxMenu *menu, wxWindow *eventHandler)
{
    if (!menu)
        return nullptr;

    // Use shared_ptr(new ...) instead of make_shared
    // make_shared embeds object in control block, but wxWidgets calls delete directly
    // on child windows, which corrupts heap when used with make_shared allocation
    auto customMenu = std::shared_ptr<CustomMenu>(new CustomMenu());
    customMenu->m_sourceMenu = menu;
    customMenu->m_updateHandler = eventHandler;

    size_t count = menu->GetMenuItemCount();
    for (size_t i = 0; i < count; ++i)
    {
        wxMenuItem *wxItem = menu->FindItemByPosition(i);
        if (!wxItem)
            continue;

        if (wxItem->IsSeparator())
        {
            customMenu->AppendSeparator();
        }
        else if (wxItem->IsSubMenu())
        {
            auto submenu = FromWxMenu(wxItem->GetSubMenu(), eventHandler);
            // Prefer the original SVG icon name for DPI-aware rendering; fall back to
            // the rasterized bitmap for items not registered via append_menu_item().
            wxBitmapBundle icon;
            std::string iconName = get_menuitem_icon_name(wxItem->GetId());
            if (!iconName.empty())
            {
                wxBitmapBundle *bndl = get_bmp_bundle(iconName);
                if (bndl && bndl->IsOk())
                    icon = *bndl;
            }
            else if (wxItem->GetBitmap().IsOk())
                icon = wxBitmapBundle::FromBitmap(wxItem->GetBitmap());

            customMenu->m_items.emplace_back(wxItem->GetId(), CustomMenuItem::SourceLabel(*wxItem), submenu, icon);
            customMenu->m_items.back().enabled = wxItem->IsEnabled();
        }
        else
        {
            // Prefer the original SVG icon name for DPI-aware rendering; fall back to
            // the rasterized bitmap for items not registered via append_menu_item().
            wxBitmapBundle icon;
            std::string iconName = get_menuitem_icon_name(wxItem->GetId());
            if (!iconName.empty())
            {
                wxBitmapBundle *bndl = get_bmp_bundle(iconName);
                if (bndl && bndl->IsOk())
                    icon = *bndl;
            }
            else if (wxItem->GetBitmap().IsOk())
                icon = wxBitmapBundle::FromBitmap(wxItem->GetBitmap());

            // The full label, with its shortcut
            customMenu->m_items.emplace_back(wxItem->GetId(), CustomMenuItem::SourceLabel(*wxItem), icon,
                                             wxItem->IsEnabled(), wxItem->IsCheckable(), wxItem->IsChecked());

            // Capture menu and menu item ID for callback
            // On Windows, callbacks may be bound to parent menu, not submenu, so try multiple dispatch methods
            int itemId = wxItem->GetId();
            wxMenu *wxMenuPtr = menu;
            customMenu->m_items.back().callback = [eventHandler, wxMenuPtr, itemId]()
            {
                wxCommandEvent evt(wxEVT_MENU, itemId);
                evt.SetEventObject(wxMenuPtr);

                // Try multiple ways to dispatch the event (Windows binds to parent menu, not submenu)
                bool handled = false;

                // 1. Try the menu itself
                if (!handled && wxMenuPtr)
                    handled = wxMenuPtr->ProcessEvent(evt);

                // 2. Try walking up the menu hierarchy to find parent menus
                if (!handled)
                {
                    wxMenu *parentMenu = wxMenuPtr ? wxMenuPtr->GetParent() : nullptr;
                    while (parentMenu && !handled)
                    {
                        evt.SetEventObject(parentMenu);
                        handled = parentMenu->ProcessEvent(evt);
                        parentMenu = parentMenu->GetParent();
                    }
                }

                // 3. Try the event handler (e.g., GLCanvas, MainFrame)
                if (!handled && eventHandler)
                {
                    evt.SetEventObject(eventHandler);
                    handled = eventHandler->ProcessWindowEvent(evt);
                }

                // 4. Try the top-level window as last resort
                if (!handled)
                {
                    if (wxWindow *topWindow = wxTheApp->GetTopWindow())
                    {
                        evt.SetEventObject(topWindow);
                        topWindow->ProcessWindowEvent(evt);
                    }
                }
            };
        }
    }

    customMenu->m_eventHandler = eventHandler;
    return customMenu;
}

void CustomMenu::OnDismiss()
{
    // If this is a submenu, tell the parent to clear its submenu tracking
    // This handles the case where wxPopupTransientWindow dismisses us unexpectedly
    if (m_parentMenu && m_parentMenu->m_openSubmenu.get() == this)
    {
        m_parentMenu->m_openSubmenu.reset();
        m_parentMenu->m_submenuItemIndex = -1;
        m_parentMenu->m_submenuClickLock = false;
#ifdef __WXGTK__
        // wx closed this submenu alone on a press on its parent, and hiding it ended the pointer grab: the parent
        // stays open and takes the grab again
        m_parentMenu->RegrabPointer();
#endif
    }

    CloseSubmenu();
    StopSubmenuTimer();
    m_hoverIndex = -1;

    // Clear from active context menu if this is the root menu
    if (!m_parentMenu)
    {
        // wx closes a menu here on a press outside it (on Windows and GTK before the press reaches its window): a
        // left press on the anchor tells the anchor the press closed its menu
        if (wxGetMouseState().LeftIsDown())
            NoteAnchorPressClose(wxGetMousePosition());
        s_activeContextMenu.reset();
        // Uninstall mouse filter
        CustomMenuMouseFilter::Uninstall();
    }

    // Fire the dismiss callback and release the self-reference exactly once.
    // Item activation closes the menu via Hide()+Dismiss(), which skips OnDismiss(), so
    // NotifyDismissed() is also called from ActivateItem(); the guard makes that safe.
    NotifyDismissed();

#ifdef __APPLE__
    // Popup() is bypassed on macOS, so only hide the window here.
    // Calling wxPopupTransientWindow::OnDismiss() after Show()/Hide() can
    // trigger Cocoa assertions about unbalanced event tracking.
    Hide();
#else
    wxPopupTransientWindow::OnDismiss();
#endif
}

void CustomMenu::NotifyDismissed()
{
    // Run exactly once, no matter which teardown path reaches us. Without this guard the
    // dismiss callback (consumer cleanup) and the self-reference release would either be
    // skipped (item activation bypasses OnDismiss) or run twice.
    if (m_dismissNotified)
        return;
    m_dismissNotified = true;

    // Avoid CallAfter during shutdown - the event loop is gone.
    const bool appShuttingDown = !wxTheApp || !wxTheApp->IsMainLoopRunning();

    // Call the dismiss callback if set (for context menus that need notification)
    if (m_dismissCallback)
    {
        if (!appShuttingDown)
        {
            auto callback = m_dismissCallback;
            wxTheApp->CallAfter([callback]() { callback(); });
        }
        else
        {
            // During shutdown, call directly
            m_dismissCallback();
        }
    }

    // Notify parent CustomMenuBarItem that menu was dismissed
    if (wxWindow *parent = GetParent())
    {
#ifdef __WXGTK__
        // Hiding the menu ends its pointer grab, and GTK sends the window under the pointer an enter event before a
        // deferred call runs: on the menu bar entry that opened the menu, that enter opens it again while the bar is
        // still in menu mode. The bar is told at once; the deferred notification below then finds nothing to do.
        if (!appShuttingDown)
        {
            for (wxWindow *win = parent; win != nullptr; win = win->GetParent())
            {
                if (auto *menuBar = dynamic_cast<CustomMenuBar *>(win))
                {
                    menuBar->OnMenuDismissed();
                    break;
                }
            }
        }
#endif
        if (!appShuttingDown)
        {
            parent->CallAfter(
                [parent]()
                {
                    wxWindow *win = parent;
                    while (win)
                    {
                        if (auto *menuBar = dynamic_cast<CustomMenuBar *>(win))
                        {
                            menuBar->OnMenuDismissed();
                            break;
                        }
                        win = win->GetParent();
                    }
                });
        }
        // During shutdown, skip notification - menu bar is being destroyed anyway
    }

    // Clear the self-reference to allow destruction
    if (m_selfRef)
    {
        if (!appShuttingDown)
        {
            auto selfRef = std::move(m_selfRef);
            wxTheApp->CallAfter(
                [selfRef]()
                {
                    // selfRef goes out of scope here, allowing destruction
                });
        }
        else
        {
            // During shutdown, just clear directly
            m_selfRef.reset();
        }
    }
}

void CustomMenu::OnPaint(wxPaintEvent & /*evt*/)
{
    wxAutoBufferedPaintDC dc(this);
    Render(dc);
}

void CustomMenu::Render(wxDC &dc)
{
    wxSize size = GetSize();

    // Get colors from UIColors
    wxColour bgColor = UIColors::MenuBackground();
    wxColour borderColor = UIColors::AccentPrimary(); // preFlight Orange

    // Clear entire window first (handles the margin outside the rounded rect)
    dc.SetBrush(wxBrush(bgColor));
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.DrawRectangle(0, 0, size.x, size.y);

    // Draw rounded rectangle border with 1px inset to fit within window region
    int borderInset = std::max(1, static_cast<int>(m_dpiScale));
    dc.SetPen(wxPen(borderColor, borderInset));
    dc.DrawRoundedRectangle(borderInset, borderInset, size.x - borderInset * 2, size.y - borderInset * 2,
                            m_scaledCornerRadius);

    // Draw items
    int y = m_scaledPadding;
    for (size_t i = 0; i < m_items.size(); ++i)
    {
        const auto &item = m_items[i];
        int itemH = item.isSeparator ? m_separatorHeight : m_itemHeight;
        wxRect rect(0, y, size.x, itemH);

        if (item.isSeparator)
        {
            DrawSeparator(dc, rect);
        }
        else
        {
            bool isHovered = ((int) i == m_hoverIndex);
            DrawItem(dc, item, rect, isHovered);
        }

        y += itemH;
    }
}

void CustomMenu::DrawItem(wxDC &dc, const CustomMenuItem &item, const wxRect &rect, bool isHovered)
{
    wxColour textColor = item.enabled ? UIColors::MenuText() : UIColors::InputForegroundDisabled();
    wxColour hoverBg = UIColors::MenuHover();

    // Draw hover background with scaled deflate and corner radius
    if (isHovered && item.enabled)
    {
        dc.SetBrush(wxBrush(hoverBg));
        dc.SetPen(*wxTRANSPARENT_PEN);
        // Inset hover rect slightly from edges (scaled)
        wxRect hoverRect = rect;
        hoverRect.Deflate(m_scaledHoverDeflateX, m_scaledHoverDeflateY);
        dc.DrawRoundedRectangle(hoverRect, m_scaledHoverRadius);
    }

    int x = rect.x + m_scaledPadding;

    // Draw checkmark or icon
    if (m_iconWidth > 0)
    {
        if (item.checkable && item.checked)
        {
            DrawCheckmark(dc, wxRect(x, rect.y, m_iconWidth, rect.height), isHovered);
        }
        else if (item.icon.IsOk())
        {
            wxBitmap bmp = item.icon.GetBitmapFor(this);
            if (bmp.IsOk())
            {
#ifdef __APPLE__
                // On Retina, GetHeight() returns physical pixels but
                // drawing coordinates are logical.  Use GetLogicalHeight().
                int bmpH = bmp.GetLogicalHeight();
#else
                int bmpH = bmp.GetHeight();
#endif
                int iconY = rect.y + (rect.height - bmpH) / 2;
                dc.DrawBitmap(bmp, x + m_scaledIconPadding, iconY, true);
            }
        }
        x += m_iconWidth;
    }
    else
    {
        // Small indent when no icons present (scaled)
        x += m_scaledIndent;
    }

    // Draw label
    dc.SetTextForeground(textColor);
    dc.SetFont(GetFont().IsOk() ? GetFont() : wxSystemSettings::GetFont(wxSYS_DEFAULT_GUI_FONT));

    int textY = rect.y + (rect.height - dc.GetCharHeight()) / 2;
    dc.DrawText(item.displayLabel, x, textY);

    // Draw shortcut (right-aligned) with scaled gap
    if (!item.shortcut.empty())
    {
        wxColour shortcutColor = item.enabled ? UIColors::SecondaryText() : UIColors::InputForegroundDisabled();
        dc.SetTextForeground(shortcutColor);

        int shortcutX = rect.GetRight() - m_scaledPadding - m_scaledShortcutGap - dc.GetTextExtent(item.shortcut).x;
        dc.DrawText(item.shortcut, shortcutX, textY);
    }

    // Draw submenu arrow
    if (item.submenu)
    {
        DrawSubmenuArrow(dc, rect, isHovered && item.enabled);
    }
}

void CustomMenu::DrawSeparator(wxDC &dc, const wxRect &rect)
{
    wxColour sepColor = UIColors::HeaderDivider();
    int penWidth = std::max(1, static_cast<int>(m_dpiScale));
    dc.SetPen(wxPen(sepColor, penWidth));

    int y = rect.y + rect.height / 2;
    int x1 = rect.x + m_scaledPadding + (m_iconWidth > 0 ? m_iconWidth : m_scaledIndent);
    int x2 = rect.GetRight() - m_scaledPadding;
    dc.DrawLine(x1, y, x2, y);
}

void CustomMenu::DrawSubmenuArrow(wxDC &dc, const wxRect &rect, bool isHovered)
{
    wxColour arrowColor = isHovered ? UIColors::MenuText() : UIColors::SecondaryText();

    int arrowSize = m_scaledArrowSize;
    int x = rect.GetRight() - m_scaledPadding - arrowSize - m_scaledSubmenuGap;
    int y = rect.y + (rect.height - arrowSize) / 2;

    wxPoint points[3] = {wxPoint(x, y), wxPoint(x + arrowSize, y + arrowSize / 2), wxPoint(x, y + arrowSize)};

    dc.SetBrush(wxBrush(arrowColor));
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.DrawPolygon(3, points);
}

void CustomMenu::DrawCheckmark(wxDC &dc, const wxRect &rect, bool /*isHovered*/)
{
    wxColour checkColor = UIColors::AccentPrimary();

    int size = m_scaledCheckSize;
    int offset = static_cast<int>(2 * m_dpiScale);
    int x = rect.x + (rect.width - size) / 2 + offset;
    int y = rect.y + (rect.height - size) / 2;

    int penWidth = std::max(2, static_cast<int>(2 * m_dpiScale));
    dc.SetPen(wxPen(checkColor, penWidth));
    dc.DrawLine(x, y + size / 2, x + size / 3, y + size - offset);
    dc.DrawLine(x + size / 3, y + size - offset, x + size, y);
}

int CustomMenu::HitTest(const wxPoint &pt) const
{
    if (pt.x < 0 || pt.x >= GetSize().x)
        return -1;

    int y = m_scaledPadding;
    for (size_t i = 0; i < m_items.size(); ++i)
    {
        int itemH = m_items[i].isSeparator ? m_separatorHeight : m_itemHeight;
        if (pt.y >= y && pt.y < y + itemH)
        {
            if (m_items[i].isSeparator)
                return -1;
            return static_cast<int>(i);
        }
        y += itemH;
    }
    return -1;
}

wxRect CustomMenu::GetItemRect(int index) const
{
    if (index < 0 || index >= (int) m_items.size())
        return wxRect();

    int y = m_scaledPadding;
    for (int i = 0; i < index; ++i)
    {
        y += m_items[i].isSeparator ? m_separatorHeight : m_itemHeight;
    }

    int itemH = m_items[index].isSeparator ? m_separatorHeight : m_itemHeight;
    // Use m_totalWidth instead of GetSize().x for more reliable positioning
    int width = m_totalWidth > 0 ? m_totalWidth : GetSize().x;
    return wxRect(0, y, width, itemH);
}

#ifdef __WXGTK__
int CustomMenu::PollPointerSource(void *menu)
{
    auto *self = static_cast<CustomMenu *>(menu);
    if (self->PollPointer())
        return G_SOURCE_CONTINUE;
    // Returning G_SOURCE_REMOVE ends this source, so it is not removed a second time; a poll the menu started since
    // keeps its own id
    GSource *current = g_main_current_source();
    if (current != nullptr && g_source_get_id(current) == self->m_pointerPollSource)
        self->m_pointerPollSource = 0;
    return G_SOURCE_REMOVE;
}

void CustomMenu::StopPointerPoll()
{
    if (m_pointerPollSource != 0)
    {
        g_source_remove(m_pointerPollSource);
        m_pointerPollSource = 0;
    }
}

void CustomMenu::RegrabPointer()
{
    if (!IsShown())
        return;
    GtkWidget *widget = static_cast<GtkWidget *>(GetHandle());
    GdkWindow *window = widget != nullptr ? gtk_widget_get_window(widget) : nullptr;
    if (window == nullptr)
        return;
    GdkDevice *pointer = gdk_seat_get_pointer(gdk_display_get_default_seat(gdk_window_get_display(window)));
    if (pointer == nullptr)
        return;
    // The grab wxPopupTransientWindow::Show takes: events of the application's own windows go to them, every other
    // press and motion to this menu
    const GdkEventMask mask = GdkEventMask(GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                           GDK_POINTER_MOTION_HINT_MASK | GDK_POINTER_MOTION_MASK);
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gdk_device_grab(pointer, window, GDK_OWNERSHIP_NONE, TRUE, mask, nullptr, GDK_CURRENT_TIME);
    G_GNUC_END_IGNORE_DEPRECATIONS
}

bool CustomMenu::PollPointer()
{
    // The poll ends with the menu; a hidden menu touches nothing
    if (!IsShown())
        return false;
    // A held button, an inactive application or a pointer that has not moved since the last tick leaves everything
    // as it is, so one move acts once
    if (wxGetMouseState().ButtonIsDown(wxMOUSE_BTN_ANY) || !wxTheApp->IsActive())
        return true;
    const wxPoint screenPt = wxGetMousePosition();
    CustomMenu *deepest = this;
    while (deepest->m_openSubmenu && deepest->m_openSubmenu->IsShown())
        deepest = deepest->m_openSubmenu.get();
    const bool moved = screenPt != m_pointerPolledAt;
    const bool deepestChanged = deepest != m_pointerPolledMenu;
    if (!moved && !deepestChanged)
        return true;
    m_pointerPolledAt = screenPt;
    m_pointerPolledMenu = deepest;

    // The deepest open menu holds the grab and gets its own motion. When it has just become the deepest (its submenu
    // closed), the end of the submenu's grab cleared its mark, so it gets one motion at the pointer.
    if (deepest->GetScreenRect().Contains(screenPt))
    {
        if (deepestChanged)
        {
            wxMouseEvent motion(wxEVT_MOTION);
            motion.SetPosition(deepest->ScreenToClient(screenPt));
            motion.SetEventObject(deepest);
            deepest->OnMouseMove(motion);
        }
        return true;
    }

    // Over an open parent menu: that menu gets the motion in its own coordinates, so it marks its item and opens or
    // closes its submenu as its own motion does
    for (CustomMenu *ancestor = deepest->m_parentMenu; ancestor != nullptr; ancestor = ancestor->m_parentMenu)
    {
        if (ancestor->IsShown() && ancestor->GetScreenRect().Contains(screenPt))
        {
            wxMouseEvent motion(wxEVT_MOTION);
            motion.SetPosition(ancestor->ScreenToClient(screenPt));
            motion.SetEventObject(ancestor);
            ancestor->OnMouseMove(motion);
            return true;
        }
    }

    // Over the menu bar that opened this menu: the entry under the pointer opens as entering it does. A menu opened
    // there replaces this one, whose poll then ends.
    for (wxWindow *win = GetParent(); win != nullptr; win = win->GetParent())
    {
        if (auto *menuBar = dynamic_cast<CustomMenuBar *>(win))
        {
            menuBar->OpenMenuAt(screenPt);
            return IsShown();
        }
    }
    return true;
}
#endif

void CustomMenu::OnMouseMove(wxMouseEvent &evt)
{
    int index = HitTest(evt.GetPosition());

    if (index != m_hoverIndex)
    {
        m_hoverIndex = index;
        Refresh();

        // Handle submenu opening with delay using static timer
        StopSubmenuTimer();

        if (index >= 0 && m_items[index].submenu && m_items[index].enabled)
        {
            // If different from current open submenu, start timer to open
            if (index != m_submenuItemIndex)
            {
                m_submenuClickLock = false; // Clear lock when hovering on different submenu item
                m_pendingSubmenuIndex = index;
                StartSubmenuTimer(this, index);
            }
            // Note: When hovering back on the submenu item, do NOT clear the click lock
            // The lock should only be cleared when opening a different submenu
        }
        else if (m_openSubmenu && index != m_submenuItemIndex)
        {
            // Only start close timer if click lock is not active
            // (click lock prevents accidental close right after clicking a submenu item)
            if (!m_submenuClickLock)
            {
                m_pendingSubmenuIndex = -1;
                StartSubmenuTimer(this, -1);
            }
        }
    }
    else if (index >= 0 && m_items[index].submenu && m_items[index].enabled && !m_openSubmenu)
    {
        // Same item but submenu is closed - reopen it
        m_pendingSubmenuIndex = index;
        StartSubmenuTimer(this, index);
    }
}

void CustomMenu::OnMouseDown(wxMouseEvent &evt)
{
    // For submenu items, open immediately on mouse down (don't wait for mouse up)
    int index = HitTest(evt.GetPosition());
    if (index >= 0 && m_items[index].submenu && m_items[index].enabled)
    {
        StopSubmenuTimer();
        m_pendingSubmenuIndex = -1;
        m_hoverIndex = index;
        Refresh();
        OpenSubmenu(index);
    }
    // Regular items are handled on mouse up
}

void CustomMenu::OnMouseUp(wxMouseEvent &evt)
{
    int index = HitTest(evt.GetPosition());
    if (index >= 0)
    {
        // For submenu items, do NOT call ActivateItem - it triggers wxPopupTransientWindow
        // to dismiss the submenu. The submenu is already open from HandleClickInMenuHierarchy.
        if (m_items[index].submenu && m_items[index].enabled)
        {
            StopSubmenuTimer();
            m_pendingSubmenuIndex = -1;
            return; // Don't call ActivateItem for submenu items
        }
        ActivateItem(index);
    }
}

bool CustomMenu::ProcessLeftDown(wxMouseEvent &event)
{
    // Use wxGetMousePosition for reliable screen coordinates
    wxPoint screenPt = wxGetMousePosition();

    // Check if click is inside this menu
    wxRect menuRect = GetScreenRect();
    if (menuRect.Contains(screenPt))
    {
        // Click is inside this menu
        wxPoint localPt = ScreenToClient(screenPt);
        int index = HitTest(localPt);
        if (index >= 0 && m_items[index].submenu && m_items[index].enabled)
        {
            // Clicked on a submenu item - open it immediately on mouse down
            StopSubmenuTimer();
            m_pendingSubmenuIndex = -1;
            m_hoverIndex = index;
            Refresh();
            OpenSubmenu(index);
        }
        // Return false to keep the popup open and allow OnMouseUp to handle regular items
        return false;
    }

    // Check if click is inside an open submenu (recursive)
    if (m_openSubmenu && m_openSubmenu->ContainsPoint(screenPt))
    {
        // Let the submenu handle it
        return false;
    }

    // If this is a submenu, check whether the click is on the parent menu's submenu item
    // This prevents the submenu from being dismissed when clicking on the parent's "Add Shape" etc.
    if (m_parentMenu)
    {
        wxRect parentRect = m_parentMenu->GetScreenRect();
        if (parentRect.Contains(screenPt))
        {
            // Click is on parent menu - check if it's on the submenu item that opened us
            wxPoint parentLocalPt = m_parentMenu->ScreenToClient(screenPt);
            int parentIndex = m_parentMenu->HitTest(parentLocalPt);
            if (parentIndex == m_parentMenu->m_submenuItemIndex)
            {
                // Click is on the submenu item that opened this submenu - don't dismiss
                return false;
            }
        }
    }

    // A press on the anchor within its grace keeps the popup open; returning true also keeps the popup's handler
    // from reposting the press to the window beneath, so the anchor does not act on it either
    if (IsAnchorPressInGrace(screenPt))
        return true;

    // Click is outside - let the base class dismiss the popup
    return wxPopupTransientWindow::ProcessLeftDown(event);
}

void CustomMenu::OnMouseLeave(wxMouseEvent & /*evt*/)
{
    // Don't clear hover if we have an open submenu
    if (!m_openSubmenu)
    {
        m_hoverIndex = -1;
        Refresh();
    }
}

void CustomMenu::OnKeyDown(wxKeyEvent &evt)
{
    // A hidden menu takes no key, and a key with Ctrl, Alt or Cmd is the application's
    if (!IsShown() || (evt.GetModifiers() & ~wxMOD_SHIFT) != 0)
    {
        evt.Skip();
        return;
    }

    int keyCode = evt.GetKeyCode();

    switch (keyCode)
    {
    case WXK_UP:
        SelectItem(m_hoverIndex - 1);
        break;

    case WXK_DOWN:
        SelectItem(m_hoverIndex + 1);
        break;

    case WXK_LEFT:
        if (m_parentMenu)
        {
            // The parent closes this submenu, so it no longer counts it as open and Right opens it again
            m_parentMenu->CloseSubmenu();
        }
        else if (m_openSubmenu)
        {
            CloseSubmenu();
        }
        break;

    case WXK_RIGHT:
        if (m_hoverIndex >= 0 && m_items[m_hoverIndex].submenu)
        {
            OpenSubmenu(m_hoverIndex);
        }
        break;

    case WXK_RETURN:
    case WXK_NUMPAD_ENTER:
        if (m_hoverIndex >= 0)
        {
            ActivateItem(m_hoverIndex);
        }
        break;

    case WXK_ESCAPE:
        CloseAllSubmenus();
        Dismiss();
        break;

    default:
        // Check for accelerator key
        if (keyCode >= 'A' && keyCode <= 'Z')
        {
            HandleAccelerator(static_cast<wxChar>(keyCode));
        }
        else if (keyCode >= 'a' && keyCode <= 'z')
        {
            HandleAccelerator(static_cast<wxChar>(wxToupper(keyCode)));
        }
        else
        {
            evt.Skip();
        }
        break;
    }
}

void CustomMenu::OnAppActivate(wxActivateEvent &evt)
{
    evt.Skip(); // Let other handlers process the event
    if (!evt.GetActive() && IsShown())
    {
        // Under seamless/virtualized compositors (e.g. Qubes) the popup is its own X
        // window, so opening it makes the main frame report an app-deactivate, which would close
        // the menu on the very click that opened it. Ignore deactivations within the show grace.
        if (is_in_show_grace())
            return;
        // App is being deactivated (losing focus) - close this menu. A root menu closes with its submenus and its
        // notification, which its owner and the menu bar wait for. A close by wx itself (a focus loss) hides the menu
        // first, so this runs only when nothing else closed it.
        if (!m_parentMenu)
        {
            CloseAllSubmenus();
            DismissAndNotify();
        }
        else
        {
            Dismiss();
        }
    }
}

void CustomMenu::SelectItem(int index)
{
    // The mark moves from `index` in the direction of travel to the next item that can be picked, wrapping at
    // either end: a separator and a disabled item are passed over, as neither draws a mark. With no such item
    // the mark stays where it is.
    const int count = (int) m_items.size();
    const int direction = (index > m_hoverIndex) ? 1 : -1;
    for (int step = 0; step < count; ++step)
    {
        if (index < 0)
            index = count - 1;
        else if (index >= count)
            index = 0;
        if (!m_items[index].isSeparator && m_items[index].enabled)
        {
            m_hoverIndex = index;
            Refresh();
            return;
        }
        index += direction;
    }
}

void CustomMenu::ActivateItem(int index)
{
    if (index < 0 || index >= (int) m_items.size())
        return;

    const auto &item = m_items[index];

    if (!item.enabled)
        return;

    if (item.submenu)
    {
        OpenSubmenu(index);
        return;
    }

    // Store selected ID and copy the callback before any teardown, so neither the selected id
    // nor the action depends on this menu's storage once it begins closing.
    m_selectedId = item.id;
    auto callback = item.callback;

    // Find the root menu before calling CloseAllSubmenus,
    // because CloseAllSubmenus sets m_parentMenu to nullptr and breaks the chain
    CustomMenu *rootMenu = this;
    while (rootMenu->m_parentMenu)
    {
        rootMenu = rootMenu->m_parentMenu;
    }

    // Keep the root alive across the action and the dismissal below, in case the action
    // spins a nested event loop (e.g. a modal dialog) that would otherwise destroy it mid-call.
    std::shared_ptr<CustomMenu> keepRoot = rootMenu->m_selfRef;

    // A pending submenu open or close holds the address of a menu, and every menu of this chain is freed soon after
    // the action returns, so the timer is stopped before the action runs
    if (GetSubmenuTimer()->Target() != nullptr)
        DBG_COUNT_LOAD("GUI_MENU_TIMER_STOPPED_ON_ACTIVATE");
    StopSubmenuTimer();

    // Close all submenus
    CloseAllSubmenus();

    // Hide the root menu (which will hide everything since submenus are gone)
    rootMenu->Hide();

    // Dismiss the root menu. Note: the Hide() above makes wxPopupTransientWindow::Dismiss()
    // skip OnDismiss(), so the dismiss callback is fired explicitly via NotifyDismissed() below.
    rootMenu->Dismiss();

    // Also use static tracking for extra safety
    DismissActiveContextMenu();

    // Execute the item action while the menu is still alive (the self-reference is only
    // released by NotifyDismissed() afterwards).
    if (callback)
        callback();

    // Item activation bypasses OnDismiss(), so fire the dismiss callback and release
    // the self-reference here. Otherwise the menu and its consumer state leak (e.g.
    // m_tracking_popup_menu stuck true, which silently suppresses later slicing-error dialogs).
    rootMenu->NotifyDismissed();
}

void CustomMenu::HandleAccelerator(wxChar key)
{
    for (int i = 0; i < (int) m_items.size(); ++i)
    {
        if (m_items[i].accelerator == key && m_items[i].enabled && !m_items[i].isSeparator)
        {
            m_hoverIndex = i;
            Refresh();
            ActivateItem(i);
            return;
        }
    }
}

void CustomMenu::OpenSubmenu(int itemIndex)
{
    if (itemIndex < 0 || itemIndex >= (int) m_items.size())
    {
        return;
    }

    const auto &item = m_items[itemIndex];
    if (!item.submenu)
    {
        return;
    }

    // A greyed item never opens its submenu, whether a key, the pointer or the timer asks
    if (!item.enabled)
    {
        DBG_COUNT_LOAD("GUI_MENU_DISABLED_SUBMENU_REFUSED");
        return;
    }

    // If same submenu already open, do nothing
    if (m_submenuItemIndex == itemIndex && m_openSubmenu)
    {
        return;
    }

    // Verify this window is valid before proceeding
    if (!GetHandle())
        return;

    // Close existing submenu
    CloseSubmenu();

    // Set up submenu relationships first
    item.submenu->m_parentMenu = this;
    item.submenu->m_eventHandler = m_eventHandler;

    // Create the submenu window BEFORE calculating size (required for correct sizing)
    if (!item.submenu->GetParent())
        item.submenu->Create(this);

    // Calculate size after window is created
    item.submenu->RefreshFromSource();
    item.submenu->CalculateSize();

    // Position submenu to the right of this item with a small gap (scaled)
    wxRect itemRect = GetItemRect(itemIndex);
    wxPoint screenPos = ClientToScreen(wxPoint(itemRect.GetRight() + m_scaledSubmenuGap, itemRect.GetTop()));

    // Validate the screen position - if ClientToScreen returned garbage, bail out
    if (screenPos.x < -10000 || screenPos.x > 100000 || screenPos.y < -10000 || screenPos.y > 100000)
    {
        return; // Invalid coordinates, don't try to open submenu
    }

    // Check if submenu would go off right edge - use internal calculated width
    int submenuWidth = item.submenu->m_totalWidth;

    int displayIndex = wxDisplay::GetFromWindow(this);
    if (displayIndex == wxNOT_FOUND)
        displayIndex = 0;

    bool openedLeft = false;
    if (displayIndex >= 0 && displayIndex < (int) wxDisplay::GetCount())
    {
        wxDisplay display(displayIndex);
        wxRect screenRect = display.GetClientArea();

        // The submenu stands right of the item, or left of this menu with a small gap (scaled), as submenu_place
        // decides from the side this menu itself stands on. The item is as wide as this menu.
        wxPoint leftPos = ClientToScreen(wxPoint(0, 0));
        if (leftPos.x > -10000 && leftPos.x < 100000)
        {
            const SubmenuPlace place = submenu_place(leftPos.x, itemRect.GetWidth(), submenuWidth, m_scaledSubmenuGap,
                                                     screenRect.GetLeft(), screenRect.GetRight(), m_openedLeft);
            if (place.opened_left)
            {
                screenPos.x = place.left;
                openedLeft = true;
            }
        }
    }
    item.submenu->m_openedLeft = openedLeft;

    item.submenu->ShowAt(screenPos, this);

    // A submenu shown over a menu of its own chain had no room on the side it opened on, and covers part of that menu
    // while it is open
    if (item.submenu->IsShown())
    {
        const wxRect shown = item.submenu->GetScreenRect();
        const MenuRect shownRect{shown.x, shown.y, shown.width, shown.height};
        for (const CustomMenu *outer = this; outer != nullptr; outer = outer->m_parentMenu)
        {
            const wxRect rect = outer->GetScreenRect();
            if (menu_rects_meet(shownRect, {rect.x, rect.y, rect.width, rect.height}))
            {
                DBG_COUNT_LOAD("GUI_MENU_SUBMENU_OVER_MENU");
                break;
            }
        }
    }

    m_openSubmenu = item.submenu;
    m_submenuItemIndex = itemIndex;
}

void CustomMenu::CloseSubmenu()
{
    if (m_openSubmenu)
    {
        m_openSubmenu->CloseSubmenu(); // Recursive
        m_openSubmenu->Dismiss();
        m_openSubmenu->m_parentMenu = nullptr;
        m_openSubmenu.reset();
        m_submenuItemIndex = -1;
#ifdef __WXGTK__
        // Hiding the submenu ended the pointer grab, which a shown menu holds so that a press outside the application
        // reaches it
        RegrabPointer();
#endif
    }
}

void CustomMenu::CloseAllSubmenus()
{
    CloseSubmenu();

    if (m_parentMenu)
    {
        m_parentMenu->CloseAllSubmenus();
    }
}

// Static callback for the submenu timer
static void HandleSubmenuTimerCallback(CustomMenu *menu, int itemIndex)
{
    if (menu && menu->IsShown())
    {
        menu->HandleTimerAction(itemIndex);
    }
}

void CustomMenu::HandleTimerAction(int itemIndex)
{
    if (itemIndex >= 0)
    {
        OpenSubmenu(itemIndex);
    }
    else
    {
        CloseSubmenu();
    }
}

} // namespace DSKY
