///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/
///|/ Released under AGPLv3 or higher
///|/
#pragma once

#include <cstddef>
#include <vector>

// Where the drawn menus of one chain stand and which of them takes a point, with no toolkit, so that the unit layer
// holds the rules

namespace DSKY
{

// A rectangle of the screen in pixels
struct MenuRect
{
    int left = 0, top = 0, width = 0, height = 0;
};

// Whether the rectangle holds the point: its left and top edges are in it, its right and bottom edges are not
inline bool menu_rect_holds(const MenuRect &rect, int x, int y)
{
    return x >= rect.left && y >= rect.top && x - rect.left < rect.width && y - rect.top < rect.height;
}

// Which menu of a chain of open menus takes a point of the screen: the deepest one that holds it, which is the one
// drawn on top. rects are the shown menus, outermost first. -1 where none holds the point.
inline int menu_chain_at(const std::vector<MenuRect> &rects, int x, int y)
{
    for (size_t i = rects.size(); i > 0; --i)
        if (menu_rect_holds(rects[i - 1], x, y))
            return static_cast<int>(i - 1);
    return -1;
}

// Whether two rectangles share a pixel
inline bool menu_rects_meet(const MenuRect &a, const MenuRect &b)
{
    return a.left < b.left + b.width && b.left < a.left + a.width && a.top < b.top + b.height &&
           b.top < a.top + a.height;
}

// Where a submenu stands beside its parent, before it is held on the screen
struct SubmenuPlace
{
    int left = 0;
    bool opened_left = false;
};

// parent_left and parent_width: the parent menu on the screen. width: the submenu's. gap: between the two menus.
// screen_left and screen_right: the first and the last pixel of the display's client area. parent_opened_left: the
// parent itself stands left of its own parent.
inline SubmenuPlace submenu_place(int parent_left, int parent_width, int width, int gap, int screen_left,
                                  int screen_right, bool parent_opened_left)
{
    const int right = parent_left + parent_width - 1 + gap;
    const int left = parent_left - width - gap;
    // A submenu of a menu that stands left of its parent keeps going left, so that the chain does not turn back over
    // the menus it came from: the left where it fits, and the right otherwise
    if (parent_opened_left)
    {
        if (left >= screen_left)
            return {left, true};
        return {right, false};
    }
    // Any other submenu: the right where it fits, and the left otherwise, whether the left fits or not
    if (right + width <= screen_right)
        return {right, false};
    return {left, true};
}

} // namespace DSKY
