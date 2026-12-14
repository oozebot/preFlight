///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <utility>
#include <vector>

#include <wx/weakref.h>
#include <wx/window.h>

namespace DSKY
{

// Stops a window and everything in it from drawing while its content changes, and repaints it
// once when the last lock on it ends. On Windows that is one WM_SETREDRAW on the window alone,
// where wxWindow::Freeze visits every descendant and invalidates each shown one on the thaw
// (thousands of windows in the sidebar); a window that is not on screen is not locked at all.
// A window that floats over an OpenGL canvas, as the sidebar does, has its children locked
// instead of itself, so the canvas keeps drawing around it. Elsewhere it is wx's freeze.
class RedrawLock
{
public:
    explicit RedrawLock(wxWindow *window);
    ~RedrawLock();
    RedrawLock(const RedrawLock &) = delete;
    RedrawLock &operator=(const RedrawLock &) = delete;

private:
    wxWeakRef<wxWindow> m_window;
#ifdef _WIN32
    // The windows sent WM_SETREDRAW: the window itself, or the children of one over an OpenGL canvas
    std::vector<std::pair<wxWeakRef<wxWindow>, WXWidget>> m_handles;
#endif
    bool m_locked{false};
};

// Paints what a window and the windows in it have waiting to be painted, before returning
void paint_pending_now(wxWindow *window);

} // namespace DSKY
