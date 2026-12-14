///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <wx/popupwin.h>
#include <wx/timer.h>
#include <wx/eventfilter.h>
#include <wx/weakref.h>
#include <vector>
#include <functional>
#include <memory>
#include <set>
#include <chrono>

#include "../wxExtensions.hpp"

namespace DSKY
{

class CustomMenu;

// ============================================================================
// CustomMenuMouseFilter - Dismisses menus on clicks outside menu hierarchy, and the open menu or combo list on Escape
// ============================================================================

class CustomMenuMouseFilter : public wxEventFilter
{
public:
    static void Install();
    static void Uninstall();

    // A drawn popup that is not a CustomMenu (a combo's list) closes on Escape through this filter: it registers with
    // the function that closes it when it is shown and unregisters when it is hidden, and the filter stays installed
    // meanwhile. One popup is registered at a time; registering another unregisters the previous one.
    static void RegisterEscapePopup(wxWindow *popup, std::function<void()> close);
    static void UnregisterEscapePopup(wxWindow *popup);

    int FilterEvent(wxEvent &event) override;

private:
    CustomMenuMouseFilter() = default;
    // Closes the shown root menu with its submenus, or else the shown registered popup; false when neither is shown
    static bool CloseShownPopupOnEscape();
    // A key press (char hook or key down) other than an Escape that closed a popup, while a root menu that owns the
    // keyboard is shown: a navigation key goes to the menu, a key with Ctrl, Alt or Cmd closes the menu and goes on,
    // any other is consumed
    int FilterMenuKeyPress(const wxKeyEvent &key);
    // Hands a plain key press to the menu's own key handling, when that menu is still shown
    static void DeliverMenuKey(const std::weak_ptr<CustomMenu> &target, int code);
    // A character or a key release while a root menu is shown: consumed when it belongs to a press the menu took
    int FilterMenuKeyFollowUp(const wxKeyEvent &key, wxEventType type);
    static CustomMenuMouseFilter *s_instance;
    static int s_refCount;
    static wxWindow *s_escapePopup;
    static std::function<void()> s_escapeClose;
    // The last left press was inside a menu and consumed there: its release is the menu's too
    bool m_left_pressed_in_menu{false};
    // Key codes of the presses the menu took: their releases are consumed too
    std::set<int> m_keysTaken;
    // The time stamp and button of the last press, so a double-click event that repeats that press is not acted on
    // a second time
    long m_lastPressStamp{0};
    int m_lastPressButton{0};
};

// ============================================================================
// CustomMenuItem - Represents a single menu item
// ============================================================================

struct CustomMenuItem
{
    int id{wxID_ANY};
    wxString label;
    wxString shortcut;     // Extracted from label (after \t)
    wxString displayLabel; // Label without shortcut and with & removed for display
    wxChar accelerator{0}; // The character after & for keyboard navigation
    wxBitmapBundle icon;
    bool enabled{true};
    bool checked{false};
    bool checkable{false};
    bool isSeparator{false};
    std::shared_ptr<CustomMenu> submenu;
    std::function<void()> callback;

    // Construct a regular menu item
    CustomMenuItem(int id, const wxString &label, const wxBitmapBundle &icon = wxBitmapBundle(), bool enabled = true,
                   bool checkable = false, bool checked = false);

    // Construct a separator
    static CustomMenuItem Separator();

    // Construct a submenu item
    CustomMenuItem(int id, const wxString &label, std::shared_ptr<CustomMenu> submenu,
                   const wxBitmapBundle &icon = wxBitmapBundle());

    // The text the drawn menu builds its item from for a wx item. A plain item: its label as it is, with its shortcut.
    // A submenu's item: its label with the menu codes stripped and each && of the label kept, which the item draws as
    // one &.
    static wxString SourceLabel(const wxMenuItem &item);

private:
    void parseLabel(const wxString &label);
};

// ============================================================================
// CustomMenu - Custom-drawn popup menu with full theming support
// ============================================================================

class CustomMenu : public wxPopupTransientWindow
{
public:
    CustomMenu();
    explicit CustomMenu(wxWindow *parent);
    ~CustomMenu() override;

    void Create(wxWindow *parent);

    // Building the menu
    void Append(int id, const wxString &label, const wxString &help = wxEmptyString, wxItemKind kind = wxITEM_NORMAL);
    void Append(int id, const wxString &label, const wxBitmapBundle &icon, const wxString &help = wxEmptyString,
                wxItemKind kind = wxITEM_NORMAL);
    void AppendSeparator();
    void AppendSubMenu(std::shared_ptr<CustomMenu> submenu, const wxString &label,
                       const wxBitmapBundle &icon = wxBitmapBundle());

    // Insert at the front (index 0), shifting existing items down. Used to add a
    // leading section above items converted from a wxMenu.
    void Prepend(int id, const wxString &label, const wxBitmapBundle &icon = wxBitmapBundle());
    void PrependSeparator();
    void PrependSubMenu(std::shared_ptr<CustomMenu> submenu, const wxString &label,
                        const wxBitmapBundle &icon = wxBitmapBundle());

    // Set callback for a menu item by ID
    void SetCallback(int id, std::function<void()> callback);

    // Enable/disable items. The using keeps the window's own Enable(bool) visible beside the per-item one.
    using wxPopupTransientWindow::Enable;
    void Enable(int id, bool enable);
    bool IsEnabled(int id) const;

    // Check/uncheck items
    void Check(int id, bool check);
    bool IsChecked(int id) const;

    // Show the menu at a position (relative to parent or screen)
    void ShowAt(const wxPoint &pos, wxWindow *parent = nullptr);
    void ShowBelow(wxWindow *anchor); // Show below a control (for menu bar)

    // Convert from wxMenu
    static std::shared_ptr<CustomMenu> FromWxMenu(wxMenu *menu, wxWindow *eventHandler = nullptr);

    // Get the selected item ID after menu closes (-1 if none)
    int GetSelectedId() const { return m_selectedId; }

    // Set a callback to be called when the menu is dismissed
    void SetDismissCallback(std::function<void()> callback) { m_dismissCallback = std::move(callback); }

    // Give the menu an anchor window: for grace_ms after the menu is shown, a left press inside the anchor's
    // screen rectangle does not dismiss the menu, and on_press_ignored runs once for each such press. A press
    // anywhere else, and every press after the grace, dismisses it as without an anchor; a grace of 0 has no such
    // press. A left press on the anchor that closes the menu is recorded for the anchor (TakeAnchorPressClose). Set
    // before ShowAt().
    void SetAnchor(wxWindow *anchor, int grace_ms, std::function<void()> on_press_ignored = {});

    // True for a left press at screenPt inside the anchor while the menu has been shown for less than the grace
    bool IsAnchorPressInGrace(const wxPoint &screenPt) const;

    // True once when a root menu anchored on this window closed during a left press on it, within the last
    // ANCHOR_PRESS_CLOSE_MS: the press the anchor is handling closed its menu before reaching it. Clears the record.
    static bool TakeAnchorPressClose(const wxWindow *anchor);

    // A shown root menu owns the keyboard: the arrows and Enter go to it, a key with Ctrl, Alt or Cmd closes it and
    // goes on, and every other key is consumed. With keys passing through, the menu takes only Escape and every other
    // key goes to the focused control, for a menu the user did not open on purpose. Set before ShowAt().
    void SetKeysPassThrough(bool pass) { m_keysPassThrough = pass; }

#ifdef __WXMSW__
    // wx calls this before a window outside the popup handles a button press or a focus change; the anchor's
    // own press within the grace leaves the menu open, and its press after the grace closes it and is recorded for it
    void MSWDismissUnfocusedPopup() override;
#endif

#ifdef __WXGTK__
    // Popup() gives the menu the focus; the menu takes no keys itself, so the focus stays where it was
    void SetFocus() override {}
#endif

    // True for a short window right after the menu is shown. Used to ignore spurious dismiss
    // triggers (a stray app-deactivate or outside-click) that seamless/virtualized compositors
    // deliver as part of opening the menu, which would otherwise close it on the opening click.
    bool is_in_show_grace() const;

    // Dismiss any active context menu (call before showing a new one)
    static void DismissActiveContextMenu();

    // Close the menu as a click outside it does: hide it and run OnDismiss(), which fires the dismiss
    // callback, releases the mouse filter and frees a menu kept alive by KeepAliveUntilDismissed()
    void DismissWithNotify() { DismissAndNotify(); }

    // Close the shown root menu (a context menu or a menu bar menu) and its submenus as DismissWithNotify() does;
    // false when none is shown
    static bool CloseActiveMenuOnEscape();

    // True while a root menu (a context menu or a menu bar menu) is shown
    static bool IsActiveContextMenuShown()
    {
        const std::shared_ptr<CustomMenu> active = s_activeContextMenu.lock();
        return active != nullptr && active->IsShown();
    }

    // Set this menu as the active context menu (will be dismissed when another is shown)
    // For context menus that use KeepAliveUntilDismissed
    void SetAsActiveContextMenu();

    // Set this menu as active with an external shared_ptr (for menu bar menus)
    void SetAsActiveContextMenu(std::shared_ptr<CustomMenu> menuPtr);

    // Keep the menu alive until dismissed (call with shared_from_this for context menus)
    void KeepAliveUntilDismissed(std::shared_ptr<CustomMenu> self) { m_selfRef = std::move(self); }

    // Check if a screen point is inside this menu or any of its open submenus
    bool ContainsPoint(const wxPoint &screenPt) const;

    // Check if the active context menu (or its submenus) contains the point
    static bool ActiveMenuContainsPoint(const wxPoint &screenPt);

    // Handle a press or release inside the menu hierarchy (called from mouse filter since popup doesn't
    // receive clicks): a press marks the item and opens a submenu item's submenu, a release activates a
    // regular item
    static void HandleClickInMenuHierarchy(const wxPoint &screenPt, bool release);

#ifdef PREFLIGHT_TEST_HOOKS
    // An item as it is drawn: its label as drawn, its rectangle on the screen, and whether it opens a submenu
    struct DrawnItem
    {
        wxString label;
        wxRect rect;
        bool submenu{false};
    };
    // A shown menu as it is drawn: its rectangle on the screen, the place in items of the item it marks or -1, and
    // every item that is no separator
    struct DrawnMenu
    {
        wxRect rect;
        int marked{-1};
        std::vector<DrawnItem> items;
    };
    // This menu and its open submenus as they are drawn, outermost first; empty where this menu is not shown. It only
    // reads, for the test hooks.
    std::vector<DrawnMenu> DrawnChain() const;
#endif

protected:
    void OnDismiss() override;
    bool ProcessLeftDown(wxMouseEvent &event) override;

public:
    // Call during app shutdown to clean up all bound events
    static void CleanupAllMenus();

    // Called by static timer to handle submenu open/close
    void HandleTimerAction(int itemIndex);

private:
#ifdef __WXOSX__
    // Gives the keyboard back to the window the root menu was opened in, which a shown or clicked panel takes
    void RaiseRootOwner();
#endif
    // Event handlers
    void OnPaint(wxPaintEvent &evt);
    void OnMouseMove(wxMouseEvent &evt);
    void OnMouseDown(wxMouseEvent &evt);
    void OnMouseUp(wxMouseEvent &evt);
    void OnMouseLeave(wxMouseEvent &evt);
    void OnKeyDown(wxKeyEvent &evt);
    void OnAppActivate(wxActivateEvent &evt);

    // Rendering
    void Render(wxDC &dc);
    void DrawItem(wxDC &dc, const CustomMenuItem &item, const wxRect &rect, bool isHovered);
    void DrawSeparator(wxDC &dc, const wxRect &rect);
    void DrawSubmenuArrow(wxDC &dc, const wxRect &rect, bool isHovered);
    void DrawCheckmark(wxDC &dc, const wxRect &rect, bool isHovered);

    // Layout
    void CalculateSize();
    int HitTest(const wxPoint &pt) const;
    wxRect GetItemRect(int index) const;

    // Submenu management
    void OpenSubmenu(int itemIndex);
    void CloseSubmenu();
    void CloseAllSubmenus();

    // Selection
    void SelectItem(int index);
    void ActivateItem(int index);

    // Fire the dismiss callback, notify the menu bar, and release the self-reference.
    // Idempotent (guarded by m_dismissNotified) so it can be safely invoked from every teardown
    // path, including item activation which bypasses OnDismiss().
    void NotifyDismissed();
    void HandleAccelerator(wxChar key);

    // Helper to get item by ID
    CustomMenuItem *FindItemById(int id);
    const CustomMenuItem *FindItemById(int id) const;

    // Data
    std::vector<CustomMenuItem> m_items;
    int m_hoverIndex{-1};
    int m_selectedId{-1};
    wxWindow *m_eventHandler{nullptr};

    // The wxMenu a FromWxMenu menu was built from and the window its items' update handlers are
    // bound on: every show asks them again what is enabled and checked, as a native menu does
    wxMenu *m_sourceMenu{nullptr};
    wxWindow *m_updateHandler{nullptr};
    void RefreshFromSource();

    // Layout metrics (base values at 100% DPI)
    int m_itemHeight{0};
    int m_separatorHeight{0};
    int m_iconWidth{0};
    int m_shortcutWidth{0};
    int m_totalWidth{0};
    int m_totalHeight{0};
    int m_padding{4}; // Reduced from 8 to match native Windows menus
    int m_iconPadding{4};
    int m_cornerRadius{8};

    // DPI-scaled values (computed in CalculateSize, used in drawing)
    double m_dpiScale{1.0};
    int m_scaledPadding{4};
    int m_scaledIconPadding{4};
    int m_scaledCornerRadius{8};
    int m_scaledIconSize{20};     // Base icon size scaled for DPI
    int m_scaledIndent{10};       // Indent when no icons
    int m_scaledShortcutGap{20};  // Gap before shortcut
    int m_scaledSubmenuArrow{20}; // Submenu arrow space
    int m_scaledSmallGap{5};      // Small gap after content
    int m_scaledMinWidth{160};    // Minimum menu width
    int m_scaledArrowSize{6};     // Submenu arrow size
    int m_scaledCheckSize{10};    // Checkmark size
    int m_scaledHoverDeflateX{4}; // Hover rect deflate X
    int m_scaledHoverDeflateY{1}; // Hover rect deflate Y
    int m_scaledHoverRadius{4};   // Hover rect corner radius
    int m_scaledSubmenuGap{4};    // Gap when opening submenu

    // Submenu handling
    std::shared_ptr<CustomMenu> m_openSubmenu;
    int m_submenuItemIndex{-1};
    int m_pendingSubmenuIndex{-1};
    bool m_submenuClickLock{false}; // Prevents close timer after clicking on submenu item
    // This menu was opened as a submenu standing left of its parent; false for a root menu. Its own submenus try the
    // left first.
    bool m_openedLeft{false};
    static constexpr int SUBMENU_DELAY_MS = 250;

#ifdef __WXGTK__
    // A shown menu's pointer grab gives the application's other windows no motion, so a shown root menu polls the
    // pointer and hands its motion over an open parent menu or over the menu bar to them
    static constexpr int POINTER_POLL_MS = 50; // safe range 30 to 100
    // A GLib timeout, not a wxTimer: a tick that finds nothing to do then sends no wx event, and so starts none of the
    // idle processing that follows every wx event. 0 when no poll runs.
    unsigned int m_pointerPollSource{0};
    // The GLib callback: polls the menu it was given and returns whether the poll goes on
    static int PollPointerSource(void *menu);
    void StopPointerPoll();
    // A submenu's hide ends the whole pointer grab: a menu that stays shown under it takes the grab again, so a press
    // outside the application still reaches it and closes it
    void RegrabPointer();
    wxPoint m_pointerPolledAt{-1, -1};
    // The deepest open menu at the last tick, compared by address only and never dereferenced
    const CustomMenu *m_pointerPolledMenu{nullptr};
    // Returns whether the poll goes on: it ends with the menu
    bool PollPointer();
#endif

    // Static timer - NOT owned by any window to avoid destruction issues
    static void StartSubmenuTimer(CustomMenu *menu, int itemIndex);
    static void StopSubmenuTimer();

    // Parent menu (for submenu chain)
    CustomMenu *m_parentMenu{nullptr};

    // Dismiss callback (for async notification when menu closes)
    std::function<void()> m_dismissCallback;

    // Guards NotifyDismissed() so the dismiss callback and self-ref release run
    // exactly once regardless of teardown path (OnDismiss, item activation, or destruction).
    bool m_dismissNotified{false};

    // Time the menu was last shown (for is_in_show_grace()).
    std::chrono::steady_clock::time_point m_shown_at{};

    // Anchor window and its press grace (SetAnchor). The weak reference clears itself if the anchor is destroyed
    // while the menu lives.
    wxWeakRef<wxWindow> m_anchor;
    int m_anchorGraceMs{0};
    std::function<void()> m_anchorPressIgnored;
    // Records a close of this menu by a left press at screenPt when screenPt is inside the anchor
    void NoteAnchorPressClose(const wxPoint &screenPt) const;
    // The anchor whose menu a press closed and when; the anchor is compared, never dereferenced. The record is taken
    // by the anchor's handler of the same press, in the same dispatch on Windows and macOS and at the next event on
    // GTK, so it lapses after this long when that press never reached the anchor. Safe range 100 to 400 ms.
    static constexpr int ANCHOR_PRESS_CLOSE_MS = 300;
    static const wxWindow *s_anchorPressClosedAnchor;
    static std::chrono::steady_clock::time_point s_anchorPressClosedAt;

    // SetKeysPassThrough()
    bool m_keysPassThrough{false};

    // Self-reference to keep menu alive until dismissed (for context menus)
    std::shared_ptr<CustomMenu> m_selfRef;

    // Static: track active context menu so we can dismiss it when showing a new one
    static std::weak_ptr<CustomMenu> s_activeContextMenu;

    // Static: track all menus that have bound to wxTheApp for cleanup during shutdown
    static std::set<CustomMenu *> s_boundMenus;

    // Allow CustomMenuBar and mouse filter to access internals
    friend class CustomMenuBarItem;
    friend class CustomMenuBar;
    friend class CustomMenuMouseFilter;

    wxDECLARE_EVENT_TABLE();
};

} // namespace DSKY
