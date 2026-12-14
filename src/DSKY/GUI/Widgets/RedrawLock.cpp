///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#include "RedrawLock.hpp"

#include <unordered_map>

#ifdef _WIN32
#include <wx/glcanvas.h>
#include <wx/msw/wrapwin.h>
#endif

namespace DSKY
{

#ifdef _WIN32
// The locks held per window, so nested locks redraw once, when the outermost ends
static std::unordered_map<WXWidget, int> &lock_counts()
{
    static std::unordered_map<WXWidget, int> counts;
    return counts;
}

// A window that shares its parent with an OpenGL canvas floats over the canvas. WM_SETREDRAW clears the visible
// style of the window it is sent to until drawing is turned back on, and the canvas then draws over that window.
static bool floats_over_gl_canvas(const wxWindow *window)
{
    const wxWindow *parent = window->GetParent();
    if (parent == nullptr)
        return false;
    for (const wxWindow *sibling : parent->GetChildren())
        if (sibling != window && dynamic_cast<const wxGLCanvas *>(sibling) != nullptr)
            return true;
    return false;
}

static void lock_window(std::vector<std::pair<wxWeakRef<wxWindow>, WXWidget>> &handles, wxWindow *window)
{
    const WXWidget handle = window->GetHandle();
    handles.emplace_back(window, handle);
    if (lock_counts()[handle]++ == 0)
        ::SendMessage(HWND(handle), WM_SETREDRAW, FALSE, 0);
}
#endif

RedrawLock::RedrawLock(wxWindow *window) : m_window(window)
{
    if (window == nullptr)
        return;
#ifdef _WIN32
    if (!window->IsShownOnScreen())
        return;
    // The window over a canvas keeps drawing; its shown children are locked in its place
    if (floats_over_gl_canvas(window))
    {
        for (wxWindow *child : window->GetChildren())
            if (!child->IsTopLevel() && child->IsShown())
                lock_window(m_handles, child);
    }
    else
        lock_window(m_handles, window);
#else
    window->Freeze();
#endif
    m_locked = true;
}

RedrawLock::~RedrawLock()
{
    if (!m_locked)
        return;
#ifdef _WIN32
    for (const auto &[window, handle] : m_handles)
    {
        auto it = lock_counts().find(handle);
        if (it == lock_counts().end() || --it->second > 0)
            continue;
        lock_counts().erase(it);
        // A window destroyed during the lock took its handle with it
        if (!window)
            continue;
        const HWND hwnd = HWND(handle);
        ::SendMessage(hwnd, WM_SETREDRAW, TRUE, 0);
        // Turning drawing back on makes the window visible: one hidden during the lock stays hidden
        if (!window->IsShown())
            ::ShowWindow(hwnd, SW_HIDE);
        else
            ::RedrawWindow(hwnd, nullptr, nullptr, RDW_ERASE | RDW_FRAME | RDW_INVALIDATE | RDW_ALLCHILDREN);
    }
#else
    if (m_window)
        m_window->Thaw();
#endif
}

void paint_pending_now(wxWindow *window)
{
    if (window == nullptr)
        return;
#ifdef _WIN32
    ::RedrawWindow(HWND(window->GetHandle()), nullptr, nullptr, RDW_UPDATENOW | RDW_ALLCHILDREN);
#else
    window->Update();
#endif
}

} // namespace DSKY
