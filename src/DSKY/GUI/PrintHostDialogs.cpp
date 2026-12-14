///|/ Copyright (c) preFlight 2025+ oozeBot, LLC
///|/ Copyright (c) Prusa Research 2018 - 2023 Oleksandra Iushchenko @YuSanka, Lukáš Matěna @lukasmatena, David Kocík @kocikdav, Vojtěch Bubník @bubnikv, Lukáš Hejl @hejllukas, Enrico Turri @enricoturri1966, Vojtěch Král @vojtechkral
///|/
///|/ preFlight is based on PrusaSlicer and released under AGPLv3 or higher
///|/
#include "PrintHostDialogs.hpp"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <iomanip>
#include <memory>
#include <optional>
#include <stdexcept>

#include <wx/frame.h>
#include <wx/progdlg.h>
#include <wx/generic/progdlgg.h>
#include <wx/sizer.h>
#include <wx/stattext.h>
#include <wx/textctrl.h>
#include <wx/checkbox.h>
#include <wx/button.h>
#include <wx/dataview.h>
#include <wx/wupdlock.h>
#include <wx/debug.h>
#include <wx/msgdlg.h>
#include <wx/datetime.h>
#include <wx/filename.h>
#include <wx/splitter.h>
#include <wx/textdlg.h>
#include <wx/timer.h>
#include <wx/toplevel.h>
#include <wx/evtloop.h>
#include <wx/utils.h>

#include <boost/log/trivial.hpp>
#include <boost/filesystem.hpp>
#include <boost/nowide/convert.hpp>

#include "GUI.hpp"
#include "GUI_App.hpp"
#include "Plater.hpp"
#include "MsgDialog.hpp"
#include "I18N.hpp"
#include "MainFrame.hpp"
#include "ModernTabBar.hpp"
#include "luminary/presets/app_config/AppConfig.hpp"
#include "NotificationManager.hpp"
#include "ExtraRenderers.hpp"
#include "wxExtensions.hpp"
#include "format.hpp"
#include "Widgets/CustomMenu.hpp"
#include "Widgets/UIColors.hpp"
#include "luminary/core/Raii.hpp"
#include "luminary/core/diagnostics/DebugCounters.hpp"
#include "luminary/io/printhost/DuetFileList.hpp"
#include "luminary/io/printhost/PrintHostDeleteTree.hpp"
#ifdef _WIN32
#include <wx/msw/wrapwin.h>
#include <wx/control.h>
#include <wx/cursor.h>
#include <wx/dcbuffer.h>
#include "Widgets/ScrollBar.hpp"
#endif

namespace fs = boost::filesystem;

namespace DSKY
{
using namespace Luminary;
using PrintHostIO::NameIssue;

static const char *CONFIG_KEY_PATH = "printhost_path";
static const char *CONFIG_KEY_GROUP = "printhost_group";
static const char *CONFIG_KEY_STORAGE = "printhost_storage";
// The folder browser's sash position in em, as text with at most one decimal ("16" or "18.5")
static const char *CONFIG_KEY_BROWSE_SASH = "printhost_browse_sash";
// The upload root's name in the tree and in the delete confirmation's location line
static const char *BROWSE_ROOT_LABEL = "gcodes";

static constexpr double BROWSE_SASH_DEFAULT_EM = 16.0;
static constexpr int BROWSE_TREE_MIN_EM = 10;
static constexpr int BROWSE_LIST_MIN_EM = 24;
// The gap in ms before each background peek, in which the event loop handles input (safe range 1 to 200)
static constexpr int BROWSE_PEEK_GAP_MS = 15;
// How often in ms a paused background peek checks again whether it may run (safe range 50 to 1000)
static constexpr int BROWSE_PEEK_PAUSE_MS = 250;

// Reads the stored sash position. Parsed by hand, so the result does not depend on the locale's decimal
// separator; anything other than digits with an optional '.' and one decimal, or a value outside 1 to
// 200 em, is refused.
static bool parse_sash_em(const std::string &text, double &em_value)
{
    int whole = 0;
    int tenths = 0;
    size_t i = 0;
    size_t digits = 0;
    for (; i < text.size() && text[i] >= '0' && text[i] <= '9' && digits < 4; ++i, ++digits)
        whole = whole * 10 + (text[i] - '0');
    if (digits == 0)
        return false;
    if (i < text.size() && text[i] == '.')
    {
        if (i + 2 != text.size() || text[i + 1] < '0' || text[i + 1] > '9')
            return false;
        tenths = text[i + 1] - '0';
        i += 2;
    }
    if (i != text.size())
        return false;
    const double value = whole + tenths / 10.0;
    if (value < 1.0 || value > 200.0)
        return false;
    em_value = value;
    return true;
}

// Writes a sash position in em with one decimal, independent of the locale.
static std::string format_sash_em(int sash_px, int em)
{
    const long tenths = std::lround(double(sash_px) * 10.0 / double(std::max(em, 1)));
    return std::to_string(tenths / 10) + "." + std::to_string(tenths % 10);
}

// One folder of the print host's folder tree. A folder whose contents are unknown (not listed yet, or
// its listing failed) holds one placeholder child, so the tree shows its expander; a listed folder
// shows one only when it has subfolders.
struct PrintHostFolderNode
{
    enum class State
    {
        Unloaded, // not listed yet
        Loaded,   // listed; entries holds the listing
        Failed,   // the listing failed; contents unknown
        Missing   // the host reported the folder as not found
    };

    std::string name; // as the host lists it
    wxString label;
    std::string path; // relative to the host's upload root, '/'-separated, empty for the root
    PrintHostFolderNode *parent{nullptr};
    std::vector<std::unique_ptr<PrintHostFolderNode>> children;
    std::vector<PrintHostDirEntry> entries; // the folder's listing, kept while Loaded
    State state{State::Unloaded};
    bool placeholder{false};
    // Set once a control has asked the model for this node's children
    mutable bool children_asked{false};
};

// The folder tree's model: folders only, each listed on demand and cached for the dialog's lifetime.
// A listed node is a container only when it has subfolders; an unknown one is a container, so its
// expander offers the listing; a missing one is not.
class PrintHostFolderModel : public wxDataViewModel
{
public:
    PrintHostFolderModel(const wxString &root_label, const wxString &placeholder_label)
        : m_root(std::make_unique<PrintHostFolderNode>()), m_placeholder_label(placeholder_label)
    {
        m_root->label = root_label;
        m_root->children.push_back(make_placeholder(m_root.get()));
    }

    PrintHostFolderNode *root() const { return m_root.get(); }

    // The icon drawn beside every folder; the placeholder has none
    void set_folder_bitmap(const wxBitmap &bitmap) { m_folder_bitmap = bitmap; }

    static wxDataViewItem to_item(const PrintHostFolderNode *node)
    {
        return wxDataViewItem(static_cast<void *>(const_cast<PrintHostFolderNode *>(node)));
    }
    static PrintHostFolderNode *to_node(const wxDataViewItem &item)
    {
        return static_cast<PrintHostFolderNode *>(item.GetID());
    }

    // The subfolder named `name`: the exact name first, else the only one equal ignoring case.
    static PrintHostFolderNode *child_named(const PrintHostFolderNode *node, const std::string &name)
    {
        const wxString wname = from_u8(name);
        PrintHostFolderNode *no_case = nullptr;
        int no_case_count = 0;
        for (const std::unique_ptr<PrintHostFolderNode> &child : node->children)
        {
            if (child->placeholder)
                continue;
            if (child->name == name)
                return child.get();
            if (child->label.CmpNoCase(wname) == 0)
            {
                no_case = child.get();
                ++no_case_count;
            }
        }
        return no_case_count == 1 ? no_case : nullptr;
    }

    // The existing node at `path`, walking only nodes already in the tree; null when there is none.
    PrintHostFolderNode *find(const std::string &path) const
    {
        PrintHostFolderNode *node = m_root.get();
        size_t start = 0;
        while (node != nullptr && !path.empty())
        {
            const size_t end = path.find('/', start);
            node = child_named(node, path.substr(start, end == std::string::npos ? std::string::npos : end - start));
            if (end == std::string::npos)
                break;
            start = end + 1;
        }
        return node;
    }

    // Drops the node's listing and subtree; it shows the placeholder until it is listed again. The
    // placeholder goes in first, so an expanded node never becomes empty and collapses.
    void reset(PrintHostFolderNode *node)
    {
        node->state = PrintHostFolderNode::State::Unloaded;
        node->entries.clear();
        if (node->children.size() == 1 && node->children.front()->placeholder)
            return;
        node->children.insert(node->children.begin(), make_placeholder(node));
        ItemAdded(to_item(node), to_item(node->children.front().get()));
        remove_children(node, 1);
    }

    // Stores the listing and puts the node's subfolders in place of the placeholder.
    void set_loaded(PrintHostFolderNode *node, std::vector<PrintHostDirEntry> entries)
    {
        node->state = PrintHostFolderNode::State::Loaded;
        node->entries = std::move(entries);
        // The subfolders are added after the placeholder while it is still among the node's children, so a
        // control that copies the children on the first addition copies the placeholder it is told about
        // below. Then the placeholder is detached and removed; a node with no subfolders loses its expander.
        for (const PrintHostDirEntry &entry : node->entries)
        {
            if (!entry.is_dir)
                continue;
            auto child = std::make_unique<PrintHostFolderNode>();
            child->name = entry.name;
            child->label = from_u8(entry.name);
            child->path = node->path.empty() ? entry.name : node->path + "/" + entry.name;
            child->parent = node;
            child->children.push_back(make_placeholder(child.get()));
            PrintHostFolderNode *added = child.get();
            node->children.push_back(std::move(child));
            ItemAdded(to_item(node), to_item(added));
        }
        std::vector<std::unique_ptr<PrintHostFolderNode>> placeholders;
        for (auto it = node->children.begin(); it != node->children.end();)
        {
            if ((*it)->placeholder)
            {
                placeholders.push_back(std::move(*it));
                it = node->children.erase(it);
            }
            else
                ++it;
        }
        for (std::unique_ptr<PrintHostFolderNode> &placeholder : placeholders)
            notify_deleted(node, placeholder.get());
    }

    // A folder whose listing failed keeps only the placeholder: its contents are unknown, so it keeps
    // an expander, and expanding it lists it again.
    void set_failed(PrintHostFolderNode *node)
    {
        reset(node);
        node->state = PrintHostFolderNode::State::Failed;
    }

    // A folder the host does not find has no children and no expander. The state is set first, so the
    // control asks for it when the last child goes.
    void set_missing(PrintHostFolderNode *node)
    {
        node->state = PrintHostFolderNode::State::Missing;
        node->entries.clear();
        remove_children(node, 0);
    }

    void GetValue(wxVariant &variant, const wxDataViewItem &item, unsigned int) const override
    {
        if (!item.IsOk())
        {
            variant << DataViewBitmapText();
            return;
        }
        const PrintHostFolderNode *node = to_node(item);
        variant << DataViewBitmapText(node->label, node->placeholder ? wxNullBitmap : m_folder_bitmap);
    }
    bool SetValue(const wxVariant &, const wxDataViewItem &, unsigned int) override { return false; }

    wxDataViewItem GetParent(const wxDataViewItem &item) const override
    {
        if (!item.IsOk())
            return wxDataViewItem(nullptr);
        return to_item(to_node(item)->parent);
    }

    bool IsContainer(const wxDataViewItem &item) const override
    {
        if (!item.IsOk())
            return true;
        const PrintHostFolderNode *node = to_node(item);
        if (node->placeholder)
            return false;
        switch (node->state)
        {
        case PrintHostFolderNode::State::Unloaded:
        case PrintHostFolderNode::State::Failed:
            return true;
        case PrintHostFolderNode::State::Loaded:
            return !node->children.empty();
        case PrintHostFolderNode::State::Missing:
            return false;
        }
        return false;
    }

    unsigned int GetChildren(const wxDataViewItem &parent, wxDataViewItemArray &array) const override
    {
        if (!parent.IsOk())
        {
            array.Add(to_item(m_root.get()));
            return 1;
        }
        const PrintHostFolderNode *node = to_node(parent);
        node->children_asked = true;
        for (const std::unique_ptr<PrintHostFolderNode> &child : node->children)
            array.Add(to_item(child.get()));
        return static_cast<unsigned int>(node->children.size());
    }

private:
    std::unique_ptr<PrintHostFolderNode> make_placeholder(PrintHostFolderNode *parent) const
    {
        auto node = std::make_unique<PrintHostFolderNode>();
        node->label = m_placeholder_label;
        node->parent = parent;
        node->placeholder = true;
        return node;
    }

    // Removes the children after the first `keep`, last first; each is detached from the node before
    // the control is told, as the control requires.
    void remove_children(PrintHostFolderNode *node, size_t keep)
    {
        while (node->children.size() > keep)
        {
            std::unique_ptr<PrintHostFolderNode> child = std::move(node->children.back());
            node->children.pop_back();
            notify_deleted(node, child.get());
        }
    }

    // Tells the control that a child, already detached, is gone. wxGTK finds the child's row in its own copy
    // of the node's children, which it makes the first time it asks the model for them, and holds none
    // before; told about a child it never copied, it fails a GTK assertion and reports the node's own row as
    // removed. So on wxGTK a child of a node whose children were never asked for is not reported: that
    // control has no row for it and copies the current children when it first asks.
    void notify_deleted(PrintHostFolderNode *node, PrintHostFolderNode *child)
    {
#ifdef __WXGTK__
        if (!node->children_asked)
            return;
#endif
        ItemDeleted(to_item(node), to_item(child));
    }

    std::unique_ptr<PrintHostFolderNode> m_root;
    wxString m_placeholder_label;
    wxBitmap m_folder_bitmap;
};

// The file list's store. The row of the file the box names is drawn in the emphasis style.
class PrintHostFileListStore : public wxDataViewListStore
{
public:
    int marked_row{-1};

    bool GetAttrByRow(unsigned int row, unsigned int, wxDataViewItemAttr &attr) const override
    {
        if (int(row) != marked_row)
            return false;
        attr.SetBold(true);
        attr.SetColour(UIColors::Warning());
        return true;
    }
};

#ifdef _WIN32
// A drawn scroll bar of the folder browser. It never takes the keyboard focus, so Tab moves between the tree and
// the list as it does without the bars.
class PrintHostBrowserScrollBar : public ScrollBar
{
public:
    PrintHostBrowserScrollBar(wxWindow *parent, int orientation)
        : ScrollBar(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, orientation)
    {
        m_container.DisableSelfFocus();
    }
};

// The file list's column header, drawn so every part of it takes the palette's colours. It shows the view's columns
// at the view's horizontal scroll position. Dragging a divider moves width between its two neighbouring columns only,
// so the columns keep their total and the header's right edge stays at the list's edge; the rows follow at once. It
// never takes the keyboard focus.
class PrintHostBrowserHeader : public wxPanel
{
public:
    PrintHostBrowserHeader(wxWindow *parent, wxDataViewCtrl *view, std::function<void()> on_drag_end)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxFULL_REPAINT_ON_RESIZE)
        , m_view(view)
        , m_on_drag_end(std::move(on_drag_end))
    {
        m_container.DisableSelfFocus();
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        SetFont(m_view->GetFont());
        // The native header's height for the view's font: the text height and 2 px above and below at 100 percent
        SetMinSize(wxSize(-1, GetCharHeight() + int(std::lround(wxGetApp().em_unit() * 0.4))));
        Bind(wxEVT_PAINT, &PrintHostBrowserHeader::on_paint, this);
        Bind(wxEVT_MOTION, &PrintHostBrowserHeader::on_mouse, this);
        Bind(wxEVT_LEFT_DOWN, &PrintHostBrowserHeader::on_mouse, this);
        Bind(wxEVT_LEFT_DCLICK, &PrintHostBrowserHeader::on_mouse, this);
        Bind(wxEVT_LEFT_UP, &PrintHostBrowserHeader::on_mouse, this);
        Bind(wxEVT_LEAVE_WINDOW, &PrintHostBrowserHeader::on_mouse, this);
        Bind(wxEVT_MOUSE_CAPTURE_LOST, [this](wxMouseCaptureLostEvent &) { end_drag(); });
    }

    // Repaints when the view's horizontal scroll position or a column width changed since the last paint
    void follow_view()
    {
        if (scroll_offset() != m_painted_offset || column_widths() != m_painted_widths)
            Refresh();
    }

    // The narrowest a column is fitted or dragged to
    static int min_column_width() { return wxGetApp().em_unit() * 4; }

private:
    // The view's horizontal scroll position in pixels
    int scroll_offset() const
    {
        int unit_x = 0;
        int unit_y = 0;
        m_view->GetScrollPixelsPerUnit(&unit_x, &unit_y);
        return m_view->GetViewStart().x * unit_x;
    }

    // The widths of the view's columns in order; a hidden column counts as 0
    std::vector<int> column_widths() const
    {
        std::vector<int> widths;
        for (unsigned int i = 0; i < m_view->GetColumnCount(); ++i)
        {
            const wxDataViewColumn *column = m_view->GetColumn(i);
            widths.push_back(column->IsHidden() ? 0 : column->GetWidth());
        }
        return widths;
    }

    // The header background over the whole width; each column's title with side padding, vertically centred, in
    // the column's alignment and shortened with an ellipsis when it does not fit; a divider at each column's right
    // edge, in the native header painter's colours
    void on_paint(wxPaintEvent &)
    {
        wxAutoBufferedPaintDC dc(this);
        const wxSize size = GetClientSize();
        dc.SetBackground(wxBrush(UIColors::HeaderBackground()));
        dc.Clear();
        dc.SetFont(GetFont());
        dc.SetTextForeground(UIColors::LabelDefault());
        dc.SetPen(wxPen(UIColors::HeaderDivider()));
        const int padding = int(std::lround(wxGetApp().em_unit() * 0.6));
        m_painted_offset = scroll_offset();
        m_painted_widths = column_widths();
        int x = -m_painted_offset;
        for (unsigned int i = 0; i < m_painted_widths.size(); ++i)
        {
            const int width = m_painted_widths[i];
            if (width <= 0)
                continue;
            if (x + width > 0 && x < size.x)
            {
                const wxDataViewColumn *column = m_view->GetColumn(i);
                const wxRect text_rect(x + padding, 0, width - 2 * padding, size.y);
                if (text_rect.width > 0)
                {
                    const wxString title = wxControl::Ellipsize(column->GetTitle(), dc, wxELLIPSIZE_END,
                                                                text_rect.width);
                    const int align = column->GetAlignment() & (wxALIGN_RIGHT | wxALIGN_CENTER_HORIZONTAL);
                    dc.DrawLabel(title, text_rect, align | wxALIGN_CENTER_VERTICAL);
                }
                // From the header's top, so the divider meets the pane's frame line above it
                dc.DrawLine(x + width - 1, 0, x + width - 1, size.y - 2);
            }
            x += width;
        }
    }

    // The visible column after column i, or -1
    int next_visible(int i) const
    {
        for (unsigned int j = unsigned(i) + 1; j < m_view->GetColumnCount(); ++j)
            if (!m_view->GetColumn(j)->IsHidden())
                return int(j);
        return -1;
    }

    // The divider nearest to x within the grip, as the column on its left, or -1. A divider is the boundary between a
    // resizable column and the visible column after it; the last column's right edge is the list's edge, not a
    // divider.
    int divider_at(int x) const
    {
        const int grip = int(std::lround(wxGetApp().em_unit() * 0.4));
        int edge = -scroll_offset();
        int found = -1;
        int nearest = grip + 1;
        for (unsigned int i = 0; i < m_view->GetColumnCount(); ++i)
        {
            const wxDataViewColumn *column = m_view->GetColumn(i);
            if (column->IsHidden())
                continue;
            edge += column->GetWidth();
            const int distance = std::abs(x - edge);
            if (column->IsResizeable() && next_visible(int(i)) >= 0 && distance <= grip && distance < nearest)
            {
                found = int(i);
                nearest = distance;
            }
        }
        return found;
    }

    void set_resize_cursor(bool on)
    {
        if (on == m_resize_cursor)
            return;
        m_resize_cursor = on;
        SetCursor(on ? wxCursor(wxCURSOR_SIZEWE) : wxNullCursor);
    }

    void on_mouse(wxMouseEvent &evt)
    {
        const int x = evt.GetX();
        if (m_drag_left >= 0)
        {
            if (evt.GetEventType() == wxEVT_MOTION)
            {
                // The pair keeps its sum: the left column takes the pointer's travel, at least the minimum and
                // leaving the right one at least the minimum, and the right column the rest. A pair at no more than
                // two minimums does not move.
                const int min_width = min_column_width();
                const int pair = m_drag_start_left + m_drag_start_right;
                int left = m_drag_start_left;
                if (pair >= 2 * min_width)
                    left = std::max(min_width, std::min(m_drag_start_left + x - m_drag_start_x, pair - min_width));
                const int right = pair - left;
                wxDataViewColumn *left_column = m_view->GetColumn(unsigned(m_drag_left));
                wxDataViewColumn *right_column = m_view->GetColumn(unsigned(m_drag_right));
                if (left != left_column->GetWidth() || right != right_column->GetWidth())
                {
                    if (left != left_column->GetWidth())
                        left_column->SetWidth(left);
                    if (right != right_column->GetWidth())
                        right_column->SetWidth(right);
                    // The rows paint from the column widths, so they follow in the same frame; the view sets its
                    // content size in its idle time
                    m_view->GetMainWindow()->Refresh();
                    Refresh();
                }
            }
            else if (evt.LeftUp())
                end_drag();
            return;
        }
        if (evt.LeftDown() || evt.LeftDClick())
        {
            const int left = divider_at(x);
            if (left >= 0)
            {
                m_drag_left = left;
                m_drag_right = next_visible(left);
                m_drag_start_x = x;
                m_drag_start_left = m_view->GetColumn(unsigned(m_drag_left))->GetWidth();
                m_drag_start_right = m_view->GetColumn(unsigned(m_drag_right))->GetWidth();
                CaptureMouse();
            }
            return;
        }
        if (evt.Leaving())
            set_resize_cursor(false);
        else if (evt.Moving())
            set_resize_cursor(divider_at(x) >= 0);
    }

    // Ends a divider drag on release or when the capture is lost
    void end_drag()
    {
        if (m_drag_left < 0)
            return;
        m_drag_left = -1;
        m_drag_right = -1;
        if (HasCapture())
            ReleaseMouse();
        set_resize_cursor(divider_at(ScreenToClient(wxGetMousePosition()).x) >= 0);
        if (m_on_drag_end)
            m_on_drag_end();
    }

    wxDataViewCtrl *m_view;
    std::function<void()> m_on_drag_end;
    // What the last paint showed; follow_view repaints when the view differs
    int m_painted_offset{0};
    std::vector<int> m_painted_widths;
    // The dragged divider's two columns and their widths when the drag started
    int m_drag_left{-1};
    int m_drag_right{-1};
    int m_drag_start_x{0};
    int m_drag_start_left{0};
    int m_drag_start_right{0};
    bool m_resize_cursor{false};
};

// One pane of the folder browser: a data view with the application's drawn scroll bars beside and below it, and for
// the list its drawn header above it, all inside a frame the pane draws, so they read as one table. The view's native
// bars and its own border are removed, since the application draws its own; the view still scrolls itself, and the
// drawn bars follow it. Each bar shows only while the content overflows in its direction. With the header, the
// columns are fitted to the view's width whenever that width changes.
class PrintHostBrowserPane : public wxPanel
{
public:
    explicit PrintHostBrowserPane(wxWindow *parent)
        : wxPanel(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxTAB_TRAVERSAL | wxFULL_REPAINT_ON_RESIZE)
    {
        SetBackgroundColour(UIColors::InputBackground());
        SetBackgroundStyle(wxBG_STYLE_PAINT);
        Bind(wxEVT_PAINT, [this](wxPaintEvent &) { paint_frame(); });
    }

    // Lays the view out with the bars, and the drawn header above it when with_header is set (the view is then
    // created with wxDV_NO_HEADER), and keeps them in step with it. The view is a child of this pane.
    void attach(wxDataViewCtrl *view, bool with_header)
    {
        m_view = view;
        m_view->ShowScrollbars(wxSHOW_SB_NEVER, wxSHOW_SB_NEVER);
        // The pane holds the minimum size; the view fills what the bars leave
        m_view->SetMinSize(wxSize(0, 0));
        m_vbar = new PrintHostBrowserScrollBar(this, wxVERTICAL);
        m_hbar = new PrintHostBrowserScrollBar(this, wxHORIZONTAL);
        m_vbar->Hide();
        m_hbar->Hide();
        if (with_header)
            m_header = new PrintHostBrowserHeader(this, m_view, [this]() { record_proportions(); });

        auto *row = new wxBoxSizer(wxHORIZONTAL);
        row->Add(m_view, 1, wxEXPAND);
        row->Add(m_vbar, 0, wxEXPAND);
        auto *sizer = new wxBoxSizer(wxVERTICAL);
        if (m_header != nullptr)
            sizer->Add(m_header, 0, wxEXPAND);
        sizer->Add(row, 1, wxEXPAND);
        sizer->Add(m_hbar, 0, wxEXPAND);
        // Everything sits inside the 1 px frame
        auto *frame = new wxBoxSizer(wxVERTICAL);
        frame->Add(sizer, 1, wxEXPAND | wxALL, 1);
        SetSizer(frame);

        // A bar scrolls the view, then takes the position the view settled on
        m_vbar->Bind(wxEVT_SCROLL_THUMBTRACK, [this](wxScrollEvent &evt) { scroll_view(-1, evt.GetPosition()); });
        m_vbar->Bind(wxEVT_SCROLL_THUMBRELEASE, [this](wxScrollEvent &evt) { scroll_view(-1, evt.GetPosition()); });
        m_hbar->Bind(wxEVT_SCROLL_THUMBTRACK, [this](wxScrollEvent &evt) { scroll_view(evt.GetPosition(), -1); });
        m_hbar->Bind(wxEVT_SCROLL_THUMBRELEASE, [this](wxScrollEvent &evt) { scroll_view(evt.GetPosition(), -1); });

        // The view applies a scroll or a resize after its own handlers have run, and the keyboard scrolls after the
        // key event, so the bars are set once the event is done
        const auto sync_after = [this](wxEvent &evt)
        {
            evt.Skip();
            CallAfter([this]() { sync(); });
        };
        m_view->Bind(wxEVT_SCROLLWIN_THUMBTRACK, sync_after);
        m_view->Bind(wxEVT_SCROLLWIN_THUMBRELEASE, sync_after);
        m_view->Bind(wxEVT_SCROLLWIN_LINEDOWN, sync_after);
        m_view->Bind(wxEVT_SCROLLWIN_LINEUP, sync_after);
        m_view->Bind(wxEVT_SCROLLWIN_PAGEDOWN, sync_after);
        m_view->Bind(wxEVT_SCROLLWIN_PAGEUP, sync_after);
        m_view->Bind(wxEVT_SIZE, sync_after);
        wxWindow *main_window = m_view->GetMainWindow();
        main_window->Bind(wxEVT_MOUSEWHEEL, sync_after);
        main_window->Bind(wxEVT_KEY_DOWN, sync_after);
        main_window->Bind(wxEVT_CHAR, sync_after);

        // Listing, expanding, selecting and showing an item scroll or resize the content without an event. The view
        // sets its content size in its own idle time, and this check runs right after it in the same idle pass, so
        // the bars are right in the next paint; when nothing changed it costs one comparison. A border or native
        // scroll styles a style update has put back are removed here too, before the paint; the border first, since
        // clearing it puts the scroll styles back.
        main_window->Bind(wxEVT_IDLE,
                          [this](wxIdleEvent &evt)
                          {
                              evt.Skip();
                              if ((m_view->GetWindowStyleFlag() & wxBORDER_MASK) != wxBORDER_NONE)
                                  clear_view_border();
                              const LONG_PTR style = ::GetWindowLongPtr((HWND) m_view->GetHWND(), GWL_STYLE);
                              if ((style & (WS_VSCROLL | WS_HSCROLL)) != 0)
                                  hide_native_bars();
                              if (read_state() != m_synced)
                                  sync();
                              // The view widens its last column itself in its idle time
                              if (m_header != nullptr)
                                  m_header->follow_view();
                          });
    }

    // Records the current column widths as the proportions the columns are fitted in: the default widths before
    // the first fit, the widths a divider drag leaves after it
    void record_proportions()
    {
        if (m_view == nullptr)
            return;
        m_proportions.clear();
        for (unsigned int i = 0; i < m_view->GetColumnCount(); ++i)
            m_proportions.push_back(double(std::max(1, m_view->GetColumn(i)->GetWidth())));
    }

    // A style update by the application's theming (the data view's border) puts the view's native scroll styles
    // back, so they are removed again after it and whenever the idle check sees them. Removed directly: the view's
    // scroll info is already the empty range, and Windows ignores an update that changes no value.
    void hide_native_bars()
    {
        if (m_view != nullptr)
            ::ShowScrollBar((HWND) m_view->GetHWND(), SB_BOTH, FALSE);
    }

    // The application's theming gives the view a simple border unless it already has one, and adds the flag to the
    // view's style as it is. Before it runs again, the view's flag is set back to the simple border, so the theming
    // leaves it alone instead of adding it to the cleared one, which is no valid border.
    void before_theming()
    {
        if (m_view != nullptr && (m_view->GetWindowStyleFlag() & wxBORDER_MASK) == wxBORDER_NONE)
            m_view->SetWindowStyleFlag((m_view->GetWindowStyleFlag() & ~wxBORDER_MASK) | wxBORDER_SIMPLE);
    }

    // After the theming: the pane's frame is the table's border, so the view's border is cleared, and the native
    // scroll styles both style updates put back are removed
    void after_theming()
    {
        if (m_view == nullptr)
            return;
        clear_view_border();
        hide_native_bars();
    }

    // Shows each bar only while its direction overflows, then sets it from the view's scroll state, in the units
    // the view scrolls by. When a bar appears or goes, the view takes or gives its space.
    void sync()
    {
        if (m_view == nullptr)
            return;
        ScrollState state = read_state();
        if (fit_columns(state.client.x))
            state = read_state();
        // Overflow is decided in pixels against the room the view has with no bar shown, so the result does not
        // depend on which bars show now, and one bar takes room from the other direction. Content that fits the
        // view's client now is taken to fit any room, since the view refits it (the last column fills the width);
        // once the view has its new size, the sync that follows decides again. A direction without a scroll unit
        // does not scroll.
        const int v_width = m_vbar->GetMinSize().x;
        const int h_height = m_hbar->GetMinSize().y;
        const wxSize room(state.client.x + (m_vbar->IsShown() ? v_width : 0),
                          state.client.y + (m_hbar->IsShown() ? h_height : 0));
        const auto overflows_x = [&state](int width)
        {
            return state.unit.x > 0 && state.content.x > state.client.x && state.content.x > width;
        };
        const auto overflows_y = [&state](int height)
        {
            return state.unit.y > 0 && state.content.y > state.client.y && state.content.y > height;
        };
        bool needs_v = overflows_y(room.y);
        bool needs_h = overflows_x(room.x);
        if (needs_v && !needs_h)
            needs_h = overflows_x(room.x - v_width);
        if (needs_h && !needs_v)
            needs_v = overflows_y(room.y - h_height);
        if (m_vbar->IsShown() != needs_v || m_hbar->IsShown() != needs_h)
        {
            m_vbar->Show(needs_v);
            m_hbar->Show(needs_h);
            // The view is resized at once; its client size and scroll position are read again
            Layout();
            state = read_state();
            if (fit_columns(state.client.x))
                state = read_state();
        }
        m_synced = state;
        if (needs_v && state.unit.y > 0)
        {
            const int total = (state.content.y + state.unit.y - 1) / state.unit.y;
            const int visible = state.client.y / state.unit.y;
            m_vbar->SetScrollbar(state.start.y, visible, total, visible);
        }
        if (needs_h && state.unit.x > 0)
        {
            const int total = (state.content.x + state.unit.x - 1) / state.unit.x;
            const int visible = state.client.x / state.unit.x;
            m_hbar->SetScrollbar(state.start.x, visible, total, visible);
        }
        if (m_header != nullptr)
            m_header->follow_view();
    }

    // A theme switch: the pane's background, both bars and the header take the new palette
    void sys_color_changed()
    {
        SetBackgroundColour(UIColors::InputBackground());
        if (m_vbar != nullptr)
            m_vbar->sys_color_changed();
        if (m_hbar != nullptr)
            m_hbar->sys_color_changed();
        if (m_header != nullptr)
            m_header->Refresh();
        Refresh();
    }

private:
    // What the bars are set from: the view start in scroll units, the pixels per unit, and the scrolled window's
    // content and client sizes in pixels
    struct ScrollState
    {
        wxPoint start{-1, -1};
        wxPoint unit{-1, -1};
        wxSize content{-1, -1};
        wxSize client{-1, -1};

        bool operator!=(const ScrollState &other) const
        {
            return start != other.start || unit != other.unit || content != other.content || client != other.client;
        }
    };

    // The scrolled window is the view's main window: the view sets its content size there, and its client area is
    // the rows' area
    ScrollState read_state() const
    {
        ScrollState state;
        state.start = m_view->GetViewStart();
        m_view->GetScrollPixelsPerUnit(&state.unit.x, &state.unit.y);
        wxWindow *main_window = m_view->GetMainWindow();
        state.content = main_window->GetVirtualSize();
        state.client = main_window->GetClientSize();
        // With the header this pane sets the column widths, so their sum is the content width at once; the view
        // sets its own copy only in its idle time
        if (m_header != nullptr)
        {
            int columns = 0;
            for (unsigned int i = 0; i < m_view->GetColumnCount(); ++i)
                if (!m_view->GetColumn(i)->IsHidden())
                    columns += m_view->GetColumn(i)->GetWidth();
            state.content.x = std::max(columns, state.client.x);
        }
        return state;
    }

    // With the header, sets the column widths to fill width in the recorded proportions, none below the minimum,
    // when width differs from the last fit; the rounding remainder goes to the first column so the sum is exact.
    // Below the sum of the minimums every column keeps the minimum and the horizontal bar takes over. Returns
    // whether the widths were set.
    bool fit_columns(int width)
    {
        const unsigned int count = m_view->GetColumnCount();
        if (m_header == nullptr || count == 0 || width <= 0 || width == m_fitted_width)
            return false;
        if (m_proportions.size() != count)
            record_proportions();
        const int min_width = PrintHostBrowserHeader::min_column_width();
        std::vector<int> widths(count, min_width);
        if (width > int(count) * min_width)
        {
            // A column whose share falls below the minimum is held there, and the others share the rest
            std::vector<bool> held(count, false);
            bool clamped = true;
            while (clamped)
            {
                clamped = false;
                int free_width = width;
                double free_total = 0.0;
                for (unsigned int i = 0; i < count; ++i)
                {
                    if (held[i])
                        free_width -= min_width;
                    else
                        free_total += m_proportions[i];
                }
                for (unsigned int i = 0; i < count; ++i)
                {
                    if (held[i])
                        continue;
                    const double share = m_proportions[i] * free_width / free_total;
                    if (share < min_width)
                    {
                        held[i] = true;
                        widths[i] = min_width;
                        clamped = true;
                    }
                    else
                        widths[i] = int(share);
                }
            }
            int sum = 0;
            for (const int column_width : widths)
                sum += column_width;
            widths[0] += width - sum;
        }
        m_fitted_width = width;
        bool changed = false;
        for (unsigned int i = 0; i < count; ++i)
        {
            wxDataViewColumn *column = m_view->GetColumn(i);
            if (column->GetWidth() != widths[i])
            {
                column->SetWidth(widths[i]);
                changed = true;
            }
        }
        // A width change only marks the view for its idle repaint, which does not come while the window is
        // being resized; the rows paint from the column widths, so they are repainted now to stay under the header
        if (changed)
            m_view->GetMainWindow()->Refresh();
        return true;
    }

    void scroll_view(int x, int y)
    {
        m_view->Scroll(x, y);
        sync();
    }

    void clear_view_border()
    {
        const long style = m_view->GetWindowStyleFlag();
        if ((style & wxBORDER_MASK) != wxBORDER_NONE)
            m_view->SetWindowStyleFlag((style & ~wxBORDER_MASK) | wxBORDER_NONE);
    }

    // The background, and a 1 px frame around the client area in the border colour of the application's input boxes
    void paint_frame()
    {
        wxAutoBufferedPaintDC dc(this);
        dc.SetBackground(wxBrush(UIColors::InputBackground()));
        dc.Clear();
        dc.SetPen(wxPen(UIColors::StaticBoxBorder()));
        dc.SetBrush(*wxTRANSPARENT_BRUSH);
        dc.DrawRectangle(wxPoint(0, 0), GetClientSize());
    }

    wxDataViewCtrl *m_view{nullptr};
    ScrollBar *m_vbar{nullptr};
    ScrollBar *m_hbar{nullptr};
    PrintHostBrowserHeader *m_header{nullptr};
    // The state the bars were last set from; the idle check compares with it
    ScrollState m_synced;
    // The column proportions the header's fit keeps, and the client width of the last fit
    std::vector<double> m_proportions;
    int m_fitted_width{-1};
};
#endif

#ifdef PREFLIGHT_TEST_HOOKS
// The test hooks' switch PREFLIGHT_PRINTHOST_BROWSE_THROW (set and not "0"): every folder-browsing call
// throws inside the dialog's guard, so the guard's catch can be exercised
static bool browse_throw_hook()
{
    const char *value = std::getenv("PREFLIGHT_PRINTHOST_BROWSE_THROW");
    return value != nullptr && *value != '\0' && std::string(value) != "0";
}
#endif

// Splits a '/'-separated path at its last slash.
static void split_path(const std::string &path, std::string &folder, std::string &name)
{
    const size_t slash = path.rfind('/');
    if (slash == std::string::npos)
    {
        folder.clear();
        name = path;
    }
    else
    {
        folder = path.substr(0, slash);
        name = path.substr(slash + 1);
    }
}

static wxString format_entry_size(const PrintHostDirEntry &entry)
{
    if (entry.is_dir)
        return wxString();
    return wxFileName::GetHumanReadableSize(wxULongLong(static_cast<wxULongLong_t>(entry.size)), "0 B");
}

// A time the host gave with its zone is shown in local time; one without a zone is the host's wall
// clock and is shown as it is.
static wxString format_entry_modified(const PrintHostDirEntry &entry)
{
    if (!entry.modified)
        return wxString();
    const wxDateTime time(wxLongLong(*entry.modified) * 1000);
    return time.Format("%Y-%m-%d %H:%M:%S", entry.modified_is_utc ? wxDateTime::TimeZone(wxDateTime::Local)
                                                                  : wxDateTime::TimeZone(wxDateTime::UTC));
}

// The sentence shown for a refused folder name (folder_name) or typed path.
static wxString name_issue_text(NameIssue issue, bool folder_name, const std::string &unusable_symbols)
{
    switch (issue)
    {
    case NameIssue::None:
        return wxString();
    case NameIssue::Empty:
        return folder_name ? _L("Enter a name for the new folder.") : _L("A file or folder name in the path is empty.");
    case NameIssue::Separator:
        return _L("A folder name cannot contain a slash or a backslash.");
    case NameIssue::Unusable:
    {
        wxString symbols;
        for (const char c : unusable_symbols)
            symbols += wxString(" ") + wxString(c);
        return _L("The name contains a character the printer does not accept:") + symbols;
    }
    case NameIssue::Control:
        return _L("The name contains a control character.");
    case NameIssue::LeadingDot:
        return _L("A name cannot start with a dot, because the printer does not list such names.");
    case NameIssue::TrailingSpaceOrDot:
        return _L("A name cannot end with a space or a dot.");
    case NameIssue::TooLong:
        return _L("A name cannot be longer than 255 bytes.");
    case NameIssue::BadUtf8:
        return _L("The name is not valid text.");
    case NameIssue::DotSegment:
        return _L("The path cannot contain a folder named . or ..");
    }
    return wxString();
}

// The English reason for the log.
static const char *name_issue_reason(NameIssue issue)
{
    switch (issue)
    {
    case NameIssue::None:
        return "none";
    case NameIssue::Empty:
        return "empty name";
    case NameIssue::Separator:
        return "separator in a name";
    case NameIssue::Unusable:
        return "unusable symbol";
    case NameIssue::Control:
        return "control character";
    case NameIssue::LeadingDot:
        return "leading dot";
    case NameIssue::TrailingSpaceOrDot:
        return "trailing space or dot";
    case NameIssue::TooLong:
        return "name too long";
    case NameIssue::BadUtf8:
        return "invalid UTF-8";
    case NameIssue::DotSegment:
        return "dot segment";
    }
    return "unknown";
}

PrintHostSendDialog::PrintHostSendDialog(const fs::path &path, PrintHostPostUploadActions post_actions,
                                         const wxArrayString &groups, const wxArrayString &storage_paths,
                                         const wxArrayString &storage_names, const PrintHost *host)
    : MsgDialog(static_cast<wxWindow *>(wxGetApp().mainframe), _L("Send G-Code to printer host"),
                _L("Upload to Printer Host with the following filename:"),
                0) // Set style = 0 to avoid default creation of the "OK" button.
                   // All buttons will be added later in this constructor
    , txt_filename(new wxTextCtrl(this, wxID_ANY))
    , combo_groups(!groups.IsEmpty() ? new wxComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition, wxDefaultSize,
                                                      groups, wxCB_READONLY)
                                     : nullptr)
    , combo_storage(storage_names.GetCount() > 1 ? new wxComboBox(this, wxID_ANY, wxEmptyString, wxDefaultPosition,
                                                                  wxDefaultSize, storage_names, wxCB_READONLY)
                                                 : nullptr)
    , post_upload_action(PrintHostPostUploadAction::None)
    , m_paths(storage_paths)
    , m_host(host)
{
#ifdef __APPLE__
    txt_filename->OSXDisableAllSmartSubstitutions();
#endif
    const AppConfig *app_config = wxGetApp().app_config;

    // Hosts that browse folders get the folder tree and file list above the box, unless the preference
    // turns the browser off; then the dialog is the plain name box every other host gets
    m_browse = m_host != nullptr && m_host->supports_folder_browsing() &&
               (!app_config->has("printhost_folder_browser") || app_config->get_bool("printhost_folder_browser"));
    if (m_browse)
        build_browser();

    auto *label_dir_hint = new wxStaticText(this, wxID_ANY,
                                            _L("Use forward slashes ( / ) as a directory separator if needed."));
    label_dir_hint->Wrap(CONTENT_WIDTH * wxGetApp().em_unit());

    content_sizer->Add(txt_filename, 0, wxEXPAND);
    content_sizer->Add(label_dir_hint);
    if (m_browse)
    {
        // Why a typed path is refused; shown only then
        m_path_issue = new wxStaticText(this, wxID_ANY, wxEmptyString);
        m_path_issue->Hide();
        content_sizer->Add(m_path_issue, 0, wxTOP, GetScaledHorizSpacing());
    }
    content_sizer->AddSpacer(GetScaledVertSpacing());

    if (combo_groups != nullptr)
    {
        // Repetier specific: Show a selection of file groups.
        auto *label_group = new wxStaticText(this, wxID_ANY, _L("Group"));
        content_sizer->Add(label_group);
        content_sizer->Add(combo_groups, 0, wxBOTTOM, 2 * GetScaledVertSpacing());
        wxString recent_group = from_u8(app_config->get("recent", CONFIG_KEY_GROUP));
        if (!recent_group.empty())
            combo_groups->SetValue(recent_group);
    }

    if (combo_storage != nullptr)
    {
        // PrusaLink specific: User needs to choose a storage
        auto *label_group = new wxStaticText(this, wxID_ANY, _L("Upload to storage") + ":");
        content_sizer->Add(label_group);
        content_sizer->Add(combo_storage, 0, wxBOTTOM, 2 * GetScaledVertSpacing());
        combo_storage->SetValue(storage_names.front());
        wxString recent_storage = from_u8(app_config->get("recent", CONFIG_KEY_STORAGE));
        if (!recent_storage.empty())
            combo_storage->SetValue(recent_storage);
    }
    else if (storage_names.GetCount() == 1)
    {
        // PrusaLink specific: Show which storage has been detected.
        auto *label_group = new wxStaticText(this, wxID_ANY, _L("Upload to storage") + ": " + storage_names.front());
        content_sizer->Add(label_group);
        m_preselected_storage = storage_paths.front();
    }

    wxString recent_path = from_u8(app_config->get("recent", CONFIG_KEY_PATH));
    if (recent_path.Length() > 0 && recent_path[recent_path.Length() - 1] != '/')
    {
        recent_path += '/';
    }
    const auto recent_path_len = recent_path.Length();
    recent_path += path.filename().wstring();
    wxString stem(path.stem().wstring());
    const auto stem_len = stem.Length();

    txt_filename->SetValue(recent_path);

    if (size_t extension_start = recent_path.find_last_of('.'); extension_start != std::string::npos)
        m_valid_suffix = recent_path.substr(extension_start);
    // .gcode suffix control
    auto validate_path = [this](const wxString &path) -> bool
    {
        if (!path.Lower().EndsWith(m_valid_suffix.Lower()))
        {
            MessageDialog msg_wingow(
                this,
                wxString::Format(_L("Upload filename doesn't end with \"%s\". Do you wish to continue?"),
                                 m_valid_suffix),
                wxString(PREFLIGHT_APP_NAME), wxYES | wxNO);
            return msg_wingow.ShowModal() == wxID_YES;
        }
        return true;
    };

    // Save locally... leads the button row in both forms. It closes the dialog as Cancel does for the upload (an
    // open right-click menu closes, nothing is queued, the background listing stops) and the caller runs the local
    // export after the dialog is gone. Not the default button; enabled whatever the typed path is.
    auto *btn_save_locally = new wxButton(this, ID_SAVE_LOCALLY, _L("Save locally..."));
    wxGetApp().SetWindowVariantForButton(btn_save_locally);
    btn_sizer->Insert(0, btn_save_locally, 0, wxRIGHT | wxALIGN_CENTER_VERTICAL, GetScaledHorizSpacing());
    btn_save_locally->Bind(wxEVT_BUTTON,
                           [this](wxCommandEvent &)
                           {
                               DBG_COUNT_LOAD("GUI_SEND_DIALOG_SAVE_LOCALLY");
                               EndDialog(ID_SAVE_LOCALLY);
                           });

    auto *btn_ok = add_button(wxID_OK, true, _L("Upload"));
    btn_ok->Bind(wxEVT_BUTTON,
                 [this, validate_path](wxCommandEvent &)
                 {
                     if (validate_path(txt_filename->GetValue()))
                     {
                         post_upload_action = PrintHostPostUploadAction::None;
                         EndDialog(wxID_OK);
                     }
                 });
    txt_filename->SetFocus();

    if (post_actions.has(PrintHostPostUploadAction::QueuePrint))
    {
        auto *btn_print = add_button(wxID_ADD, false, _L("Upload to Queue"));
        btn_print->Bind(wxEVT_BUTTON,
                        [this, validate_path](wxCommandEvent &)
                        {
                            if (validate_path(txt_filename->GetValue()))
                            {
                                post_upload_action = PrintHostPostUploadAction::QueuePrint;
                                EndDialog(wxID_OK);
                            }
                        });
    }

    if (post_actions.has(PrintHostPostUploadAction::StartPrint))
    {
        auto *btn_print = add_button(wxID_YES, false, _L("Upload and Print"));
        btn_print->Bind(wxEVT_BUTTON,
                        [this, validate_path](wxCommandEvent &)
                        {
                            if (validate_path(txt_filename->GetValue()))
                            {
                                post_upload_action = PrintHostPostUploadAction::StartPrint;
                                EndDialog(wxID_OK);
                            }
                        });
    }

    if (post_actions.has(PrintHostPostUploadAction::StartSimulation))
    {
        // Using wxID_MORE as a button identifier to be different from the other buttons, wxID_MORE has no other meaning here.
        auto *btn_simulate = add_button(wxID_MORE, false, _L("Upload and Simulate"));
        btn_simulate->Bind(wxEVT_BUTTON,
                           [this, validate_path](wxCommandEvent &)
                           {
                               if (validate_path(txt_filename->GetValue()))
                               {
                                   post_upload_action = PrintHostPostUploadAction::StartSimulation;
                                   EndDialog(wxID_OK);
                               }
                           });
    }

    // Add the "Reset Upload Preferences" button between the action buttons and Cancel
    // Only visible when user has previously used "Remember my choice" on an upload dialog
    {
        bool has_overwrite_pref = app_config->has("upload_host_always_overwrite") &&
                                  app_config->get("upload_host_always_overwrite") == "always";
        bool has_tab_switch_pref = app_config->has("switch_to_printer_tab_after_upload") &&
                                   app_config->get("switch_to_printer_tab_after_upload") != "ask";
        if (has_overwrite_pref || has_tab_switch_pref)
        {
            auto *btn_reset = new wxButton(this, wxID_ANY, _L("Reset Upload Preferences"));
            wxGetApp().SetWindowVariantForButton(btn_reset);
            btn_sizer->Add(btn_reset, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, GetScaledHorizSpacing());
            btn_reset->Bind(wxEVT_BUTTON,
                            [btn_reset](wxCommandEvent &)
                            {
                                wxGetApp().app_config->erase("", "upload_host_always_overwrite");
                                wxGetApp().app_config->erase("", "switch_to_printer_tab_after_upload");
                                btn_reset->Hide();
                                btn_reset->GetParent()->Layout();
                            });
        }
    }

    add_button(wxID_CANCEL);
    finalize();

    if (m_browse)
    {
        wxGetApp().UpdateDVCDarkUI(m_tree);
        wxGetApp().UpdateDVCDarkUI(m_list);
#ifdef _WIN32
        if (m_tree_pane != nullptr)
            m_tree_pane->after_theming();
        if (m_list_pane != nullptr)
            m_list_pane->after_theming();
#endif
        apply_browser_colors();
        // The box follows the tree and list in the tab order; it keeps the initial focus
        txt_filename->MoveAfterInTabOrder(m_btn_retry);

        // Not remembered: no setting is kept for the browsing dialog's size
        const int em = wxGetApp().em_unit();
        SetMinSize(wxSize(70 * em, 34 * em));
        SetSize(wxSize(100 * em, 45 * em));
        if (wxGetApp().mainframe && wxGetApp().mainframe->IsShownOnScreen())
            CenterOnParent();
        else
            CenterOnScreen();

        validate_box();
        txt_filename->Bind(wxEVT_TEXT,
                           [this](wxCommandEvent &evt)
                           {
                               evt.Skip();
                               on_box_edited();
                           });
        Bind(wxEVT_SYS_COLOUR_CHANGED,
             [this](wxSysColourChangedEvent &evt)
             {
                 evt.Skip();
                 on_sys_color_changed();
             });
    }

#ifdef __linux__
    // On Linux with GTK2 when text control lose the focus then selection (colored background) disappears but text color stay white
    // and as a result the text is invisible with light mode
    // Fix for print host dialog layout
    // Workaround: Unselect text selection explicitly on kill focus
    txt_filename->Bind(
        wxEVT_KILL_FOCUS,
        [this](wxEvent &e)
        {
            e.Skip();
            txt_filename->SetInsertionPoint(txt_filename->GetLastPosition());
        },
        txt_filename->GetId());
#endif /* __linux__ */

    Bind(wxEVT_SHOW,
         [=, this](const wxShowEvent &evt)
         {
             // Another similar case where the function only works with EVT_SHOW + CallAfter,
             // this time on Mac.
             CallAfter(
                 [=, this]()
                 {
                     txt_filename->SetInsertionPoint(0);
                     txt_filename->SetSelection(recent_path_len, recent_path_len + stem_len);
                 });
             // The first listing runs once the dialog is on screen, never in the constructor
             if (m_browse && evt.IsShown() && !m_open_started)
             {
                 m_open_started = true;
                 CallAfter([this]() { open_browser(); });
             }
         });
}

void PrintHostSendDialog::build_browser()
{
    const int em = wxGetApp().em_unit();
    m_recent_dir = wxGetApp().app_config->get("recent", CONFIG_KEY_PATH);
    m_unusable_symbols = m_host->get_unusable_symbols();

    // The tree and the list share a splitter the user can drag. wxSP_NO_XP_THEME makes the sash a flat
    // bar in the splitter's own (palette) background instead of the system face colour.
    m_splitter = new wxSplitterWindow(this, wxID_ANY, wxDefaultPosition, wxSize(72 * em, 24 * em),
                                      wxSP_LIVE_UPDATE | wxSP_NOBORDER | wxSP_NO_XP_THEME);
    m_splitter->SetSashGravity(0.0); // the list takes the growth
    m_splitter->SetMinimumPaneSize(BROWSE_TREE_MIN_EM * em);
    m_splitter->SetMinSize(wxSize((BROWSE_TREE_MIN_EM + BROWSE_LIST_MIN_EM + 1) * em, 12 * em));

    // Left: the folder tree, rooted at the host's upload folder
#ifdef _WIN32
    // Each data view sits in a pane that adds the application's drawn scroll bars
    m_tree_pane = new PrintHostBrowserPane(m_splitter);
    m_tree = new wxDataViewCtrl(m_tree_pane, wxID_ANY, wxDefaultPosition,
                                wxSize(int(BROWSE_SASH_DEFAULT_EM * em), 24 * em), wxDV_SINGLE | wxDV_NO_HEADER);
    m_tree_pane->attach(m_tree, false);
#else
    m_tree = new wxDataViewCtrl(m_splitter, wxID_ANY, wxDefaultPosition,
                                wxSize(int(BROWSE_SASH_DEFAULT_EM * em), 24 * em), wxDV_SINGLE | wxDV_NO_HEADER);
#endif
    m_tree_model = new PrintHostFolderModel(BROWSE_ROOT_LABEL, _L("Loading..."));
    m_tree->AssociateModel(m_tree_model);
    m_tree_model->DecRef(); // the control holds the model
    // Icon and name; inert, so no click opens an editor
    m_tree->AppendColumn(new wxDataViewColumn(wxEmptyString, new BitmapTextRenderer(false, wxDATAVIEW_CELL_INERT), 0,
                                              wxCOL_WIDTH_DEFAULT, wxALIGN_LEFT, 0));

    // Right: the shown folder's folders, then its files, in the host's order
#ifdef _WIN32
    // The pane draws the list's header, so the view has none of its own
    m_list_pane = new PrintHostBrowserPane(m_splitter);
    m_list = new wxDataViewListCtrl(m_list_pane, wxID_ANY, wxDefaultPosition, wxSize(56 * em, 24 * em),
                                    wxDV_SINGLE | wxDV_NO_HEADER);
    m_list_pane->attach(m_list, true);
#else
    m_list = new wxDataViewListCtrl(m_splitter, wxID_ANY, wxDefaultPosition, wxSize(56 * em, 24 * em), wxDV_SINGLE);
#endif
    m_list_store = new PrintHostFileListStore();
    m_list->AssociateModel(m_list_store);
    m_list_store->DecRef(); // the control holds the store
    // MSW DarkMode: the custom text renderer keeps the themed text colour on the selected row
    auto append_text_column =
        [this](const wxString &label, int width, wxAlignment align, int flags = wxDATAVIEW_COL_RESIZABLE)
    {
#ifdef _WIN32
        m_list->AppendColumn(
            new wxDataViewColumn(label, new TextRenderer(wxDATAVIEW_CELL_INERT, align | wxALIGN_CENTER_VERTICAL),
                                 m_list->GetColumnCount(), width, align, flags));
#else
        m_list->AppendTextColumn(label, wxDATAVIEW_CELL_INERT, width, align, flags);
#endif
    };
    // Name: the folder or file icon beside the name
    m_list->AppendColumn(new wxDataViewColumn(_L("Name"), new BitmapTextRenderer(false, wxDATAVIEW_CELL_INERT),
                                              m_list->GetColumnCount(), 30 * em, wxALIGN_LEFT,
                                              wxDATAVIEW_COL_RESIZABLE));
    append_text_column(_CTX(L_CONTEXT("Modified", "OfFile"), "OfFile"), 16 * em, wxALIGN_LEFT);
    append_text_column(_CTX(L_CONTEXT("Size", "OfFile"), "OfFile"), 9 * em, wxALIGN_RIGHT);
#ifdef _WIN32
    // The default widths are the proportions the columns are fitted to the list's width in
    m_list_pane->record_proportions();
#endif
    load_icons();

    // Below them: the inline notice or error, with Retry when the failed call can be repeated
    m_status = new wxStaticText(this, wxID_ANY, wxEmptyString);
    m_status->Hide();
    m_btn_retry = new wxButton(this, wxID_ANY, _L("Retry"));
    wxGetApp().SetWindowVariantForButton(m_btn_retry);
    m_btn_retry->Hide();

    // The splitter keeps each pane at least this wide while the sash is dragged; the dialog is sized
    // after finalize()
#ifdef _WIN32
    m_tree_pane->SetMinSize(wxSize(BROWSE_TREE_MIN_EM * em, 12 * em));
    m_list_pane->SetMinSize(wxSize(BROWSE_LIST_MIN_EM * em, 12 * em));
#else
    m_tree->SetMinSize(wxSize(BROWSE_TREE_MIN_EM * em, 12 * em));
    m_list->SetMinSize(wxSize(BROWSE_LIST_MIN_EM * em, 12 * em));
#endif

    // The last sash position, kept in em so a DPI change keeps the proportion
    double sash_em = BROWSE_SASH_DEFAULT_EM;
    if (!parse_sash_em(wxGetApp().app_config->get("recent", CONFIG_KEY_BROWSE_SASH), sash_em))
        sash_em = BROWSE_SASH_DEFAULT_EM;
#ifdef _WIN32
    m_splitter->SplitVertically(m_tree_pane, m_list_pane, int(sash_em * em + 0.5));
#else
    m_splitter->SplitVertically(m_tree, m_list, int(sash_em * em + 0.5));
#endif

    auto *status_sizer = new wxBoxSizer(wxHORIZONTAL);
    status_sizer->Add(m_status, 1, wxALIGN_CENTER_VERTICAL);
    status_sizer->Add(m_btn_retry, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, GetScaledHorizSpacing());
    content_sizer->Add(m_splitter, 1, wxEXPAND);
    content_sizer->Add(status_sizer, 0, wxEXPAND | wxTOP, GetScaledHorizSpacing());
    content_sizer->AddSpacer(GetScaledHorizSpacing());

    // New Folder and Refresh lead the button row, before the action buttons
    auto *btn_new_folder = new wxButton(this, wxID_ANY, _L("New Folder"));
    wxGetApp().SetWindowVariantForButton(btn_new_folder);
    auto *btn_refresh = new wxButton(this, wxID_ANY, _L("Refresh"));
    wxGetApp().SetWindowVariantForButton(btn_refresh);
    btn_sizer->Insert(0, btn_new_folder, 0, wxALIGN_CENTER_VERTICAL);
    btn_sizer->Insert(1, btn_refresh, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, GetScaledHorizSpacing());

    m_tree->Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, [this](wxDataViewEvent &) { on_tree_selection(); });
    m_tree->Bind(wxEVT_DATAVIEW_ITEM_EXPANDING, [this](wxDataViewEvent &evt) { on_tree_expanding(evt); });
    m_tree->Bind(wxEVT_DATAVIEW_ITEM_EXPANDED, [this](wxDataViewEvent &evt) { on_tree_expanded(evt); });
#ifndef __WXGTK__
    // GTK's tree view expands or collapses a row on a double click by itself; the handler would undo it there
    m_tree->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, [this](wxDataViewEvent &evt) { on_tree_activated(evt); });
#endif
    m_list->Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, [this](wxDataViewEvent &) { on_list_selection(); });
    m_list->Bind(wxEVT_DATAVIEW_ITEM_ACTIVATED, [this](wxDataViewEvent &) { on_list_activated(); });
    m_btn_retry->Bind(wxEVT_BUTTON,
                      [this](wxCommandEvent &)
                      {
                          // A copy: the retried call replaces m_retry
                          const std::function<void()> retry = m_retry;
                          if (retry)
                              retry();
                      });
    btn_new_folder->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { on_new_folder(); });
    btn_refresh->Bind(wxEVT_BUTTON, [this](wxCommandEvent &) { on_refresh(); });

    // The right-click menus, the keyboard's menu key, the Delete key and Ctrl+Shift+N. The keys are bound on the views
    // themselves: the generic view sends the menu key's event to the view and not to its main window, and its main
    // window hands every character to the view before acting on it. The name box is not bound, so Delete there edits
    // its text.
    m_tree->Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU, [this](wxDataViewEvent &evt) { on_tree_context_menu(evt); });
    m_list->Bind(wxEVT_DATAVIEW_ITEM_CONTEXT_MENU, [this](wxDataViewEvent &evt) { on_list_context_menu(evt); });
    m_tree->Bind(wxEVT_CONTEXT_MENU, [this](wxContextMenuEvent &evt) { on_menu_key(evt, true); });
    m_list->Bind(wxEVT_CONTEXT_MENU, [this](wxContextMenuEvent &evt) { on_menu_key(evt, false); });
    m_tree->Bind(wxEVT_CHAR, [this](wxKeyEvent &evt) { on_browser_key(evt, true); });
    m_list->Bind(wxEVT_CHAR, [this](wxKeyEvent &evt) { on_browser_key(evt, false); });
#ifndef _WIN32
    Bind(wxEVT_CHAR_HOOK, [this](wxKeyEvent &evt) { on_menu_char_hook(evt); });
#endif

    // The background peeks run one at a time from this one-shot timer, which notifies the dialog synchronously
    // and is stopped when the dialog ends
    m_peek_timer = std::make_unique<wxTimer>(this);
    Bind(wxEVT_TIMER, [this](wxTimerEvent &) { on_peek_timer(); }, m_peek_timer->GetId());
}

// Lists the top folder, then each level down to the last used folder, and shows that folder. A level
// that is missing falls back to the top folder with a notice; a failed call stops with the error. Only
// those listings run before the dialog is usable: the subfolders of the top folder and of each level are
// queued on the way, the shown folder's first, and peeked in the background once the folder is shown.
void PrintHostSendDialog::open_browser()
{
    if (m_host == nullptr || !IsShown())
        return;
    clear_status();
    Update(); // paint the dialog before the first blocking call

    const std::chrono::steady_clock::time_point started = std::chrono::steady_clock::now();
    const size_t listings_before = m_listings;
    const char *outcome = "failed";
    m_opening = true;
    Luminary::ScopeGuard opened([this, started, listings_before, &outcome]()
                                { end_first_view(started, m_listings - listings_before, outcome); });

    PrintHostFolderNode *root = m_tree_model->root();
    wxString error;
    m_list_dir = root->path;
    if (root->state != PrintHostFolderNode::State::Loaded)
    {
        const PrintHostBrowseResult result = load_node(root, true, error);
        if (result != PrintHostBrowseResult::Ok)
        {
            fill_list(nullptr);
            report_failure(result, error, [this]() { open_browser(); });
            return;
        }
    }
    // A top folder listed before (a Retry) has its subfolders not peeked yet queued again
    queue_peeks(root);
    m_tree->Expand(PrintHostFolderModel::to_item(root));

    // A recent path with a "." or ".." segment opens the top folder
    std::string recent;
    if (!PrintHostIO::normalize_path(m_recent_dir, recent))
        recent.clear();

    PrintHostFolderNode *node = root;
    bool fallback = false;
    size_t start = 0;
    while (!recent.empty())
    {
        const size_t end = recent.find('/', start);
        const std::string segment = recent.substr(start, end == std::string::npos ? std::string::npos : end - start);
        PrintHostFolderNode *child = PrintHostFolderModel::child_named(node, segment);
        if (child == nullptr)
        {
            fallback = true;
            break;
        }
        if (child->state != PrintHostFolderNode::State::Loaded)
        {
            m_list_dir = child->path;
            const PrintHostBrowseResult result = load_node(child, true, error);
            if (result == PrintHostBrowseResult::NotFound)
            {
                fallback = true;
                break;
            }
            if (result != PrintHostBrowseResult::Ok)
            {
                select_tree_node(child);
                fill_list(nullptr);
                report_failure(result, error, [this]() { open_browser(); });
                return;
            }
        }
        // A level listed before (a Retry, or a peek) has its subfolders not peeked yet queued here
        queue_peeks(child);
        m_tree->Expand(PrintHostFolderModel::to_item(node));
        node = child;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    if (fallback)
        node = root;

    select_tree_node(node);
    // Queues the shown folder's subfolders ahead of the others
    show_folder(node, true);
    outcome = fallback ? "fallback to the top folder" : "ok";
    if (fallback)
    {
        // The recent folder is one key for every printer, so the notice does not claim it was deleted
        set_status(_L("The last used folder was not found on this printer; showing the top folder"), StatusKind::Notice,
                   nullptr);
        DBG_COUNT_LOAD("PRINTHOST_BROWSE_RECENT_FALLBACK");
        BOOST_LOG_TRIVIAL(warning) << "Print host upload dialog: the last used folder was not found, "
                                      "the top folder is shown";
    }
}

// Every folder-browsing call on the host goes through here: a busy cursor, and an exception becomes
// Failed with its text as the detail line. A call that runs under a progress dialog goes without the
// busy cursor, so the dialog's Cancel button shows the normal pointer.
PrintHostBrowseResult PrintHostSendDialog::call_hook(const std::function<PrintHostBrowseResult(wxString &)> &call,
                                                     wxString &error, bool busy_cursor)
{
    error.clear();
    if (m_host == nullptr)
        return PrintHostBrowseResult::Unsupported;
    // Counted for the whole call, a Delete's progress dialog included, so no background peek starts inside it
    ++m_host_calls;
    Luminary::ScopeGuard call_done([this]() { --m_host_calls; });
    std::optional<wxBusyCursor> wait;
    if (busy_cursor)
        wait.emplace();
    try
    {
#ifdef PREFLIGHT_TEST_HOOKS
        if (browse_throw_hook())
            throw std::runtime_error("test hook");
#endif
        return call(error);
    }
    catch (const std::exception &ex)
    {
        wxString detail = wxString::FromUTF8(ex.what());
        if (detail.empty())
            detail = wxString(ex.what());
        error = _L("The printer's reply could not be handled") + "\n" + detail;
    }
    catch (...)
    {
        error = _L("The printer's reply could not be handled") + "\n" + "unknown exception";
    }
    DBG_COUNT_LOAD("PRINTHOST_HOOK_EXCEPTION");
    BOOST_LOG_TRIVIAL(error) << "Print host upload dialog: a folder-browsing call threw; shown as a failed call";
    return PrintHostBrowseResult::Failed;
}

// Lists the node through the host unless its listing is cached, under a busy cursor, and queues its
// subfolders for a background peek. A node waiting for its peek leaves the queue: this listing replaces
// it. A failed listing stops the background peeks, as a failed peek does. The tree shows the result; the
// list shows a single "Loading..." row first when show_loading_row is set.
PrintHostBrowseResult PrintHostSendDialog::load_node(PrintHostFolderNode *node, bool show_loading_row, wxString &error)
{
    error.clear();
    if (node->state == PrintHostFolderNode::State::Loaded)
        return PrintHostBrowseResult::Ok;
    if (node->state == PrintHostFolderNode::State::Failed || node->state == PrintHostFolderNode::State::Missing)
        m_tree_model->reset(node);
    PrintHostIO::peek_queue_remove(m_peek_queue, node->path);
    if (show_loading_row)
        this->show_loading_row();
    // Nothing yields during the call, so paint the placeholder and the loading row now
    m_tree->Refresh();
    m_tree->Update();

    wxBusyCursor wait;
    std::vector<PrintHostDirEntry> entries;
    const std::string dir = node->path;
    ++m_listings;
    const PrintHostBrowseResult result =
        call_hook([this, &dir, &entries](wxString &err)
                  { return m_host->list_directory(std::string(), dir, entries, err, nullptr); }, error);
    if (result == PrintHostBrowseResult::Ok)
    {
        m_tree_model->set_loaded(node, std::move(entries));
        queue_peeks(node);
    }
    else if (result == PrintHostBrowseResult::NotFound)
        m_tree_model->set_missing(node);
    else
    {
        m_tree_model->set_failed(node);
        stop_peeks_after_failure();
    }
    m_tree->Refresh();
    return result;
}

// Ends the first view: the listings it took and its time go to the log and the counters, and the
// background peeks queued on the way start.
void PrintHostSendDialog::end_first_view(std::chrono::steady_clock::time_point started, size_t listings,
                                         const char *outcome)
{
    m_opening = false;
    const long long elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count();
    for (size_t i = 0; i < listings; ++i)
        DBG_COUNT_LOAD("PRINTHOST_BROWSE_FIRST_VIEW_LISTINGS");
    BOOST_LOG_TRIVIAL(info) << "Print host upload dialog: first view usable (" << outcome << ") after " << listings
                            << " listings in " << elapsed_ms << " ms; " << m_peek_queue.size()
                            << " subfolders queued for a background peek";
    start_peeks();
}

// Queues each subfolder of a listed node that is not listed yet for a one-level background peek, ahead of
// every folder queued before, so the tree comes to show an expander exactly on the subfolders that have
// subfolders and a later select or expand of one costs no request. Until its peek a subfolder keeps the
// expander of an unknown folder. The peeks start at once, except during the first view, which starts them
// when it ends.
void PrintHostSendDialog::queue_peeks(PrintHostFolderNode *node)
{
    if (m_host == nullptr || node == nullptr || node->state != PrintHostFolderNode::State::Loaded)
        return;
    std::vector<std::string> paths;
    for (const std::unique_ptr<PrintHostFolderNode> &child : node->children)
        if (!child->placeholder && child->state == PrintHostFolderNode::State::Unloaded)
            paths.push_back(child->path);
    if (paths.empty())
        return;
    PrintHostIO::peek_queue_push_front(m_peek_queue, paths);
    if (!m_opening)
        start_peeks();
}

// Arms the timer for the next peek when folders are queued, and opens a run when none is open. A timer
// already armed (a peek due, or a pause) is left as it is.
void PrintHostSendDialog::start_peeks()
{
    if (m_peek_timer == nullptr || m_host == nullptr || m_peek_queue.empty())
        return;
    if (!m_peek_run_active)
    {
        m_peek_run_active = true;
        m_peek_run_done = 0;
        m_peek_paused = false;
        m_peek_run_start = std::chrono::steady_clock::now();
    }
    if (!m_peek_timer->IsRunning())
        m_peek_timer->StartOnce(BROWSE_PEEK_GAP_MS);
}

// Why a background peek may not start now, in English for the log; null when it may. Never while the
// dialog has ended or lists its first view, while a host call or a Delete runs (its confirmation and
// progress dialog included), while the right-click menu is open, while another modal dialog is open (a
// message box, the New Folder prompt), or while the event loop is yielding: the timer can fire inside any
// of them.
const char *PrintHostSendDialog::peek_blocker() const
{
    if (m_host == nullptr || !IsShown())
        return "the dialog has ended";
    if (m_opening)
        return "the first view is being listed";
    if (m_host_calls > 0)
        return "a host call runs";
    if (m_deleting)
        return "a Delete runs";
    const std::shared_ptr<CustomMenu> menu = m_browser_menu.lock();
    if (menu != nullptr && menu->IsShown())
        return "the menu is open";
    const wxEventLoopBase *loop = wxEventLoopBase::GetActive();
    if (loop != nullptr && loop->IsYielding())
        return "the event loop is yielding";
    for (wxWindowList::compatibility_iterator item = wxTopLevelWindows.GetFirst(); item; item = item->GetNext())
    {
        wxWindow *window = item->GetData();
        if (window == this || window == nullptr)
            continue;
        const wxDialog *dialog = wxDynamicCast(window, wxDialog);
        if (dialog != nullptr && dialog->IsModal())
            return "another modal dialog is open";
    }
    return nullptr;
}

// One background peek: the next queued folder still in the tree and not listed is listed without a busy
// cursor, and its expander follows the result. Nothing else changes: the selection, the scroll position,
// the list, the name box and the focus stay, except that a folder the name box names is then followed,
// as typing it does. A failed peek leaves that folder unknown with its expander and stops the queue, so
// an unreachable host costs one timeout, not one per folder; it shows no inline error, since the user did
// not ask for that folder.
void PrintHostSendDialog::on_peek_timer()
{
    if (m_host == nullptr || !IsShown())
        return;
    if (const char *blocker = peek_blocker())
    {
        // Paused, and checked again until the call, the menu or the other dialog is done; counted and
        // logged once per pause
        if (!m_peek_paused)
        {
            m_peek_paused = true;
            DBG_COUNT_LOAD("PRINTHOST_BROWSE_PEEK_PAUSED");
            BOOST_LOG_TRIVIAL(debug) << "Print host upload dialog: background peeks paused (" << blocker << ")";
        }
        m_peek_timer->StartOnce(BROWSE_PEEK_PAUSE_MS);
        return;
    }
    m_peek_paused = false;
    PrintHostFolderNode *node = nullptr;
    while (node == nullptr && !m_peek_queue.empty())
    {
        const std::string path = m_peek_queue.front();
        m_peek_queue.pop_front();
        bool complete = false;
        PrintHostFolderNode *queued = node_on_path(path, complete);
        // A folder dropped from the tree since, or listed by the user, needs no peek
        if (complete && !queued->placeholder && queued->state == PrintHostFolderNode::State::Unloaded)
            node = queued;
    }
    if (node == nullptr)
    {
        end_peek_run("drained", 0, 0);
        return;
    }

    std::vector<PrintHostDirEntry> entries;
    wxString error;
    const std::string dir = node->path;
    ++m_listings;
    ++m_peek_run_done;
    DBG_COUNT_LOAD("PRINTHOST_BROWSE_BACKGROUND_PEEK");
    const PrintHostBrowseResult result =
        call_hook([this, &dir, &entries](wxString &err)
                  { return m_host->list_directory(std::string(), dir, entries, err, nullptr); }, error, false);
    if (result == PrintHostBrowseResult::Ok)
        m_tree_model->set_loaded(node, std::move(entries));
    else if (result == PrintHostBrowseResult::NotFound)
        m_tree_model->set_missing(node);
    else
    {
        m_tree_model->set_failed(node);
        m_tree->Refresh();
        BOOST_LOG_TRIVIAL(debug) << "Print host upload dialog: a subfolder peek failed; it keeps its expander "
                                    "and the remaining peeks are skipped";
        stop_peeks_after_failure();
        return;
    }
    m_tree->Refresh();
    if (result == PrintHostBrowseResult::Ok && box_folder_node() == node)
    {
        follow_box();
        update_mark();
    }
    if (m_peek_queue.empty())
        end_peek_run("drained", 0, 0);
    else
        m_peek_timer->StartOnce(BROWSE_PEEK_GAP_MS);
}

// Empties the queue and returns how many of its folders were still waiting for their peek (in the tree
// and not listed).
size_t PrintHostSendDialog::drop_peek_queue()
{
    size_t waiting = 0;
    for (const std::string &path : m_peek_queue)
    {
        bool complete = false;
        const PrintHostFolderNode *node = node_on_path(path, complete);
        if (complete && !node->placeholder && node->state == PrintHostFolderNode::State::Unloaded)
            ++waiting;
    }
    m_peek_queue.clear();
    return waiting;
}

// A failed listing, background or explicit, stops the background peeks. The folders left waiting keep the
// expander of an unknown folder; a later select or expand of a folder queues its subfolders again.
void PrintHostSendDialog::stop_peeks_after_failure()
{
    if (m_peek_timer != nullptr)
        m_peek_timer->Stop();
    const size_t skipped = drop_peek_queue();
    for (size_t i = 0; i < skipped; ++i)
        DBG_COUNT_LOAD("PRINTHOST_BROWSE_PEEK_SKIPPED");
    if (m_peek_run_active)
        end_peek_run("stopped by a failed listing", skipped, 0);
}

// Closing the dialog drops the queue; nothing is peeked after it.
void PrintHostSendDialog::cancel_peeks()
{
    if (m_peek_timer != nullptr)
        m_peek_timer->Stop();
    const size_t dropped = drop_peek_queue();
    for (size_t i = 0; i < dropped; ++i)
        DBG_COUNT_LOAD("PRINTHOST_BROWSE_PEEK_CANCELLED");
    if (m_peek_run_active)
        end_peek_run("cancelled by closing the dialog", 0, dropped);
}

// Closes the run of background peeks with one log line: how it ended, the peeks done, the folders skipped
// after a failure or dropped at the close, and the time since its first folder was queued.
void PrintHostSendDialog::end_peek_run(const char *how, size_t skipped, size_t dropped)
{
    if (!m_peek_run_active)
        return;
    m_peek_run_active = false;
    const long long elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - m_peek_run_start)
                                     .count();
    BOOST_LOG_TRIVIAL(info) << "Print host upload dialog: background peeks " << how << ": " << m_peek_run_done
                            << " done, " << skipped << " skipped, " << dropped << " dropped, " << elapsed_ms << " ms";
}

// Lists the folder at `path` unless it is cached, expands it when asked, and shows it in the list when
// it is the list's folder.
void PrintHostSendDialog::load_path(const std::string &path, bool expand)
{
    if (m_host == nullptr || !IsShown())
        return;
    PrintHostFolderNode *node = m_tree_model->find(path);
    if (node == nullptr)
        return;
    const bool for_list = m_list_dir == node->path;
    if (node->state != PrintHostFolderNode::State::Loaded)
    {
        wxString error;
        const PrintHostBrowseResult result = load_node(node, for_list, error);
        if (result != PrintHostBrowseResult::Ok)
        {
            // A failed node keeps its placeholder for the expander; collapsed, so "Loading..." is not left showing
            const wxDataViewItem item = PrintHostFolderModel::to_item(node);
            if (result != PrintHostBrowseResult::NotFound && m_tree->IsExpanded(item))
                m_tree->Collapse(item);
            if (for_list)
            {
                fill_list(nullptr);
                update_mark();
            }
            report_failure(result, error,
                           [this, path, expand]()
                           {
                               clear_status();
                               load_path(path, expand);
                           });
            return;
        }
    }
    else if (for_list)
        queue_peeks(node); // the shown folder's subfolders, when it was reached through a peek
    if (expand)
        m_tree->Expand(PrintHostFolderModel::to_item(node));
    if (for_list)
    {
        fill_list(node);
        update_mark();
    }
}

// Shows the folder in the list, listing it first when it is not cached. write_box replaces the folder
// part of the box and keeps its name part.
void PrintHostSendDialog::show_folder(PrintHostFolderNode *node, bool write)
{
    if (node == nullptr || node->placeholder)
        return;
    clear_status();
    m_list_dir = node->path;
    if (write)
        write_box(node->path, box_name());
    if (node->state == PrintHostFolderNode::State::Loaded)
    {
        queue_peeks(node);
        fill_list(node);
        update_mark();
        return;
    }
    load_path(node->path, false);
}

// Fills the list from the node's cached listing: its folders, then its files, each in the host's order.
// A null or unlisted node leaves the list empty.
void PrintHostSendDialog::fill_list(PrintHostFolderNode *node)
{
    m_filling_list = true;
    m_list->DeleteAllItems();
    m_list_entries.clear();
    m_marked_row = -1;
    m_list_store->marked_row = -1;
    m_list_valid = node != nullptr && node->state == PrintHostFolderNode::State::Loaded;
    if (m_list_valid)
    {
        for (const PrintHostDirEntry &entry : node->entries)
            if (entry.is_dir)
                m_list_entries.push_back(entry);
        for (const PrintHostDirEntry &entry : node->entries)
            if (!entry.is_dir)
                m_list_entries.push_back(entry);
        for (size_t i = 0; i < m_list_entries.size(); ++i)
        {
            const PrintHostDirEntry &entry = m_list_entries[i];
            wxVector<wxVariant> row;
            row.push_back(list_name_value(i, false));
            row.push_back(wxVariant(format_entry_modified(entry)));
            row.push_back(wxVariant(format_entry_size(entry)));
            m_list->AppendItem(row);
        }
    }
    m_filling_list = false;
    m_list->Refresh();
}

void PrintHostSendDialog::show_loading_row()
{
    m_filling_list = true;
    m_list->DeleteAllItems();
    m_list_entries.clear();
    m_list_valid = false;
    m_marked_row = -1;
    m_list_store->marked_row = -1;
    wxVector<wxVariant> row;
    wxVariant loading;
    loading << DataViewBitmapText(_L("Loading...")); // no icon
    row.push_back(loading);
    row.push_back(wxVariant(wxString()));
    row.push_back(wxVariant(wxString()));
    m_list->AppendItem(row);
    m_filling_list = false;
    m_list->Refresh();
    m_list->Update();
}

void PrintHostSendDialog::select_tree_node(PrintHostFolderNode *node)
{
    const bool was_following = m_following;
    m_following = true;
    const wxDataViewItem item = PrintHostFolderModel::to_item(node);
    m_tree->Select(item);
    m_tree->EnsureVisible(item);
    m_following = was_following;
}

// Clears the cached listing of the node and its subtree, then lists the node again and shows it.
void PrintHostSendDialog::refresh_node(PrintHostFolderNode *node)
{
    if (node == nullptr)
        return;
    clear_status();
    m_tree_model->reset(node);
    m_list_dir = node->path;
    load_path(node->path, false);
}

void PrintHostSendDialog::report_failure(PrintHostBrowseResult result, const wxString &error,
                                         std::function<void()> retry)
{
    if (result == PrintHostBrowseResult::Unsupported)
    {
        set_status(error.empty() ? _L("Folder browsing is not available for this printer yet") : error,
                   StatusKind::Notice, nullptr);
        return;
    }
    set_status(error.empty() ? _L("The folder could not be listed") : error, StatusKind::Error, std::move(retry));
}

void PrintHostSendDialog::set_status(const wxString &text, StatusKind kind, std::function<void()> retry)
{
    m_status_kind = kind;
    m_retry = std::move(retry);
    m_status->SetLabel(text);
    m_status->Wrap(CONTENT_WIDTH * wxGetApp().em_unit());
    m_status->SetForegroundColour(kind == StatusKind::Error ? UIColors::Error() : UIColors::Warning());
    m_status->Show(!text.empty());
    m_btn_retry->Show(!text.empty() && m_retry != nullptr);
    Layout();
    m_status->Refresh();
}

void PrintHostSendDialog::clear_status()
{
    set_status(wxString(), StatusKind::Notice, nullptr);
}

void PrintHostSendDialog::on_tree_selection()
{
    if (m_following)
        return;
    const wxDataViewItem item = m_tree->GetSelection();
    if (!item.IsOk())
        return;
    const PrintHostFolderNode *node = PrintHostFolderModel::to_node(item);
    if (node->placeholder)
        return;
    // Deferred: listing changes the tree, which must not happen inside its own event
    const std::string path = node->path;
    CallAfter(
        [this, path]()
        {
            if (m_host == nullptr || !IsShown())
                return;
            show_folder(m_tree_model->find(path), true);
        });
}

// Before a listed node opens, its subfolders are queued for their peeks ahead of the others; the model is
// not changed inside the control's event. A node not listed yet is listed once it has expanded
// (on_tree_expanded), which takes it out of the queue. Skipped while code selects a node and while the
// first view is listed (the typed-path follow never lists; the other callers queue the peeks themselves).
void PrintHostSendDialog::on_tree_expanding(wxDataViewEvent &evt)
{
    const wxDataViewItem item = evt.GetItem();
    if (m_following || m_opening || !item.IsOk() || m_host == nullptr || !IsShown())
        return;
    PrintHostFolderNode *node = PrintHostFolderModel::to_node(item);
    if (!node->placeholder && node->state == PrintHostFolderNode::State::Loaded)
        queue_peeks(node);
}

void PrintHostSendDialog::on_tree_expanded(wxDataViewEvent &evt)
{
    const wxDataViewItem item = evt.GetItem();
    if (!item.IsOk())
        return;
    const PrintHostFolderNode *node = PrintHostFolderModel::to_node(item);
    if (node->placeholder || node->state == PrintHostFolderNode::State::Loaded)
        return;
    // Deferred: the expanded node shows its "Loading..." placeholder while it is listed
    const std::string path = node->path;
    CallAfter([this, path]() { load_path(path, false); });
}

// Activating a folder row (a double click away from the expander) expands or collapses it, as its expander does.
// The event is not skipped, so the view does not also take it as a click.
void PrintHostSendDialog::on_tree_activated(wxDataViewEvent &evt)
{
    const wxDataViewItem item = evt.GetItem();
    if (!item.IsOk() || !m_tree_model->IsContainer(item))
        return;
    if (m_tree->IsExpanded(item))
        m_tree->Collapse(item);
    else
        m_tree->Expand(item);
}

// Clicking a file puts its name in the box, in the shown folder.
void PrintHostSendDialog::on_list_selection()
{
    if (m_filling_list)
        return;
    const int row = m_list->GetSelectedRow();
    if (row == wxNOT_FOUND || row >= int(m_list_entries.size()))
        return;
    const PrintHostDirEntry &entry = m_list_entries[size_t(row)];
    if (entry.is_dir)
        return;
    write_box(m_list_dir, entry.name);
    update_mark();
}

// Double-clicking a folder descends into it; double-clicking a file is the same as clicking it.
void PrintHostSendDialog::on_list_activated()
{
    if (m_filling_list)
        return;
    const int row = m_list->GetSelectedRow();
    if (row == wxNOT_FOUND || row >= int(m_list_entries.size()))
        return;
    const PrintHostDirEntry entry = m_list_entries[size_t(row)];
    if (!entry.is_dir)
    {
        write_box(m_list_dir, entry.name);
        update_mark();
        return;
    }
    const PrintHostFolderNode *parent = m_tree_model->find(m_list_dir);
    const PrintHostFolderNode *child = parent != nullptr ? PrintHostFolderModel::child_named(parent, entry.name)
                                                         : nullptr;
    if (child == nullptr)
        return;
    // Deferred: the list is rebuilt, which must not happen inside its own event
    const std::string path = child->path;
    CallAfter(
        [this, path]()
        {
            if (m_host == nullptr || !IsShown())
                return;
            if (PrintHostFolderNode *node = m_tree_model->find(path))
            {
                select_tree_node(node);
                show_folder(node, true);
            }
        });
}

// The New Folder button creates the folder in the tree's selection.
void PrintHostSendDialog::on_new_folder()
{
    if (m_host == nullptr)
        return;
    const wxDataViewItem item = m_tree->GetSelection();
    PrintHostFolderNode *parent = item.IsOk() ? PrintHostFolderModel::to_node(item) : m_tree_model->root();
    if (parent->placeholder)
        parent = parent->parent;
    new_folder_in(parent->path);
}

// Asks for the new folder's name, again with the reason while the name is refused, then creates it in parent_path.
void PrintHostSendDialog::new_folder_in(const std::string &parent_path)
{
    if (m_host == nullptr)
        return;
    const wxString prompt = _L("Name of the new folder:");
    wxString message = prompt;
    wxString value;
    for (;;)
    {
        wxTextEntryDialog dlg(this, message, _L("New Folder"), value);
        wxGetApp().UpdateDlgDarkUI(&dlg);
        if (dlg.ShowModal() != wxID_OK)
            return;
        value = dlg.GetValue();
        const NameIssue issue = PrintHostIO::check_folder_name(into_u8(value), m_unusable_symbols);
        if (issue == NameIssue::None)
            break;
        // Asked again with the reason above the prompt
        message = name_issue_text(issue, true, m_unusable_symbols) + "\n\n" + prompt;
    }
    create_folder(parent_path, into_u8(value));
}

// Creates the folder, lists its parent again and selects the new folder.
void PrintHostSendDialog::create_folder(const std::string &parent_path, const std::string &name)
{
    if (m_host == nullptr || !IsShown())
        return;
    clear_status();
    const std::string path = parent_path.empty() ? name : parent_path + "/" + name;
    wxString error;
    const PrintHostBrowseResult result = call_hook(
        [this, &path](wxString &err) { return m_host->make_directory(std::string(), path, err, nullptr); }, error);
    if (result != PrintHostBrowseResult::Ok)
    {
        if (result == PrintHostBrowseResult::Unsupported)
            report_failure(result, error, nullptr);
        else
            set_status(error.empty() ? _L("The folder could not be created") : error, StatusKind::Error,
                       [this, parent_path, name]() { create_folder(parent_path, name); });
        return;
    }

    PrintHostFolderNode *parent = m_tree_model->find(parent_path);
    if (parent == nullptr)
        return;
    m_tree_model->reset(parent);
    m_list_dir = parent->path;
    select_tree_node(parent);
    wxString list_error;
    const PrintHostBrowseResult listed = load_node(parent, true, list_error);
    if (listed != PrintHostBrowseResult::Ok)
    {
        fill_list(nullptr);
        update_mark();
        report_failure(listed, list_error, [this, parent_path]() { refresh_node(m_tree_model->find(parent_path)); });
        return;
    }
    m_tree->Expand(PrintHostFolderModel::to_item(parent));
    PrintHostFolderNode *created = PrintHostFolderModel::child_named(parent, name);
    if (created == nullptr)
    {
        show_folder(parent, true);
        set_status(_L("The new folder does not appear on the printer"), StatusKind::Error,
                   [this, parent_path]() { refresh_node(m_tree_model->find(parent_path)); });
        DBG_COUNT_LOAD("PRINTHOST_MKDIR_NOT_LISTED");
        BOOST_LOG_TRIVIAL(warning) << "Print host upload dialog: the new folder was created but is not listed in "
                                      "its parent";
        return;
    }
    select_tree_node(created);
    show_folder(created, true);
}

void PrintHostSendDialog::on_refresh()
{
    if (m_host == nullptr)
        return;
    const wxDataViewItem item = m_tree->GetSelection();
    PrintHostFolderNode *node = item.IsOk() ? PrintHostFolderModel::to_node(item) : m_tree_model->root();
    if (node->placeholder)
        node = node->parent;
    select_tree_node(node);
    refresh_node(node);
}

void PrintHostSendDialog::on_box_edited()
{
    validate_box();
    follow_box();
    update_mark();
}

// A typed path is checked with the host's unusable symbols; a refused path disables the action
// buttons and says why.
void PrintHostSendDialog::validate_box()
{
    std::string normalized;
    const NameIssue issue = PrintHostIO::check_relative_path(into_u8(txt_filename->GetValue()), m_unusable_symbols,
                                                             normalized);
    const bool ok = issue == NameIssue::None;
    if (!ok && m_path_ok)
    {
        DBG_COUNT_LOAD("PRINTHOST_BROWSE_TYPED_PATH_REJECTED");
        BOOST_LOG_TRIVIAL(info) << "Print host upload dialog: typed path refused (" << name_issue_reason(issue)
                                << "), upload buttons disabled";
    }
    m_path_ok = ok;
    for (const wxWindowID id : {wxID_OK, wxID_ADD, wxID_YES, wxID_MORE})
        if (wxButton *btn = get_button(id))
            btn->Enable(ok);
    const wxString text = name_issue_text(issue, false, m_unusable_symbols);
    if (m_path_issue->GetLabel() != text)
    {
        m_path_issue->SetLabel(text);
        m_path_issue->Wrap(CONTENT_WIDTH * wxGetApp().em_unit());
        m_path_issue->SetForegroundColour(UIColors::Error());
        m_path_issue->Show(!ok);
        Layout();
    }
}

// The tree's node of the folder the box names, matched as a typed name is; null for a path with a "." or
// ".." segment and for a folder the tree does not hold.
PrintHostFolderNode *PrintHostSendDialog::box_folder_node() const
{
    std::string normalized;
    if (PrintHostIO::check_relative_path(into_u8(txt_filename->GetValue()), m_unusable_symbols, normalized) ==
        NameIssue::DotSegment)
        return nullptr;
    std::string folder, name;
    split_path(normalized, folder, name);
    return m_tree_model->find(folder);
}

// When the typed folder is already listed, the tree selects it and the list shows it. A typed folder
// waiting for its background peek is peeked next, and followed once it is listed. It never lists, never
// writes the box, and does not re-enter itself.
void PrintHostSendDialog::follow_box()
{
    if (m_following)
        return;
    PrintHostFolderNode *node = box_folder_node();
    if (node == nullptr)
        return;
    if (node->state != PrintHostFolderNode::State::Loaded)
    {
        if (node->state == PrintHostFolderNode::State::Unloaded &&
            PrintHostIO::peek_queue_promote(m_peek_queue, node->path))
            start_peeks();
        return;
    }
    if (m_list_valid && node->path == m_list_dir)
        return;
    m_following = true;
    select_tree_node(node);
    m_list_dir = node->path;
    fill_list(node);
    m_following = false;
}

// Marks the listed file whose name equals the box's name, ignoring case: a false mark is a false alarm,
// a missed one would hide an overwrite.
void PrintHostSendDialog::update_mark()
{
    int row = -1;
    if (m_list_valid)
    {
        std::string normalized, folder, name;
        PrintHostIO::check_relative_path(into_u8(txt_filename->GetValue()), m_unusable_symbols, normalized);
        split_path(normalized, folder, name);
        if (!name.empty() && from_u8(folder).CmpNoCase(from_u8(m_list_dir)) == 0)
        {
            const wxString wname = from_u8(name);
            for (size_t i = 0; i < m_list_entries.size(); ++i)
                if (!m_list_entries[i].is_dir && from_u8(m_list_entries[i].name).CmpNoCase(wname) == 0)
                {
                    row = int(i);
                    break;
                }
        }
    }
    if (row == m_marked_row)
        return;
    const int previous = m_marked_row;
    m_marked_row = row;
    m_list_store->marked_row = row;
    const bool was_filling = m_filling_list;
    m_filling_list = true;
    if (previous >= 0 && previous < int(m_list_entries.size()))
        m_list->SetValue(list_name_value(size_t(previous), false), unsigned(previous), 0);
    if (row >= 0)
        m_list->SetValue(list_name_value(size_t(row), true), unsigned(row), 0);
    m_filling_list = was_filling;
    m_list->Refresh();
}

// The Name cell of a list row: the folder or file icon and the name, with the replace mark when marked.
wxVariant PrintHostSendDialog::list_name_value(size_t row, bool marked) const
{
    const PrintHostDirEntry &entry = m_list_entries[row];
    wxString text = from_u8(entry.name);
    if (marked)
        text += " " + _L("(will be replaced)");
    wxVariant value;
    value << DataViewBitmapText(text, entry.is_dir ? m_folder_bitmap : m_file_bitmap);
    return value;
}

// The folder and file icons at the controls' scale; reloaded on a theme switch, which recolours them.
void PrintHostSendDialog::load_icons()
{
    m_folder_bitmap = get_bmp_bundle("folder")->GetBitmapFor(m_list);
    m_file_bitmap = get_bmp_bundle("file")->GetBitmapFor(m_list);
    m_tree_model->set_folder_bitmap(get_bmp_bundle("folder")->GetBitmapFor(m_tree));
}

// Writes the box from code (no text event) and selects the name's stem, as when the dialog opens.
void PrintHostSendDialog::write_box(const std::string &folder, const std::string &name)
{
    const wxString prefix = folder.empty() ? wxString() : from_u8(folder) + "/";
    const wxString wname = from_u8(name);
    txt_filename->ChangeValue(prefix + wname);
    const int dot = wname.Find('.', true);
    const long start = long(prefix.Length());
    txt_filename->SetSelection(start, start + long(dot == wxNOT_FOUND ? wname.Length() : size_t(dot)));
    validate_box();
}

// The name part of the box as typed: everything after its last slash or backslash.
std::string PrintHostSendDialog::box_name() const
{
    const std::string value = into_u8(txt_filename->GetValue());
    const size_t slash = value.find_last_of("/\\");
    return slash == std::string::npos ? value : value.substr(slash + 1);
}

void PrintHostSendDialog::apply_browser_colors()
{
    m_status->SetForegroundColour(m_status_kind == StatusKind::Error ? UIColors::Error() : UIColors::Warning());
    m_path_issue->SetForegroundColour(UIColors::Error());
    // The flat sash is drawn in the splitter's background: the dialog's own background colour
    m_splitter->SetBackgroundColour(UIColors::InputBackground());
    m_status->Refresh();
    m_path_issue->Refresh();
    m_splitter->Refresh();
}

void PrintHostSendDialog::on_sys_color_changed()
{
    wxGetApp().UpdateDlgDarkUI(this);
#ifdef _WIN32
    if (m_tree_pane != nullptr)
        m_tree_pane->before_theming();
    if (m_list_pane != nullptr)
        m_list_pane->before_theming();
#endif
    wxGetApp().UpdateDVCDarkUI(m_tree);
    wxGetApp().UpdateDVCDarkUI(m_list);
#ifdef _WIN32
    if (m_tree_pane != nullptr)
    {
        m_tree_pane->after_theming();
        m_tree_pane->sys_color_changed();
    }
    if (m_list_pane != nullptr)
    {
        m_list_pane->after_theming();
        m_list_pane->sys_color_changed();
    }
#endif
    apply_browser_colors();
    // The icons are recoloured for the new palette; the list's rows hold their icons, so they are rebuilt
    load_icons();
    if (m_list_valid)
    {
        for (size_t i = 0; i < m_list_entries.size(); ++i)
            m_list->SetValue(list_name_value(i, int(i) == m_marked_row), unsigned(i), 0);
    }
    m_tree->Refresh();
    m_list->Refresh();
}

// A right click on the tree, sent with the item under the pointer
void PrintHostSendDialog::on_tree_context_menu(wxDataViewEvent &evt)
{
    open_tree_menu(evt.GetItem(), wxGetMousePosition());
}

// A right click on the list, sent with the row under the pointer, or no item below the rows
void PrintHostSendDialog::on_list_context_menu(wxDataViewEvent &evt)
{
    open_list_menu(evt.GetItem(), wxGetMousePosition());
}

// The keyboard's menu key or Shift+F10 opens the menu of the focused node or row, below it. A context menu event
// with a position comes from the mouse (GTK sends one for a right press, macOS builds the item event from it), so it
// is passed on and the item event alone opens the menu.
void PrintHostSendDialog::on_menu_key(wxContextMenuEvent &evt, bool tree)
{
    if (evt.GetPosition() != wxDefaultPosition)
    {
        evt.Skip();
        return;
    }
    wxDataViewCtrl *view = tree ? m_tree : static_cast<wxDataViewCtrl *>(m_list);
    const wxDataViewItem item = view->GetCurrentItem();
    wxPoint anchor(0, 0);
    if (item.IsOk())
    {
        view->EnsureVisible(item);
        const wxRect rect = view->GetItemRect(item);
        if (rect.width > 0 && rect.height > 0)
            anchor = wxPoint(rect.GetLeft() + wxGetApp().em_unit(), rect.GetBottom());
    }
    const wxPoint screen_pos = view->ClientToScreen(anchor);
    if (tree)
        open_tree_menu(item, screen_pos);
    else
        open_list_menu(item, screen_pos);
}

// The keys of the tree and the list: Delete alone deletes the focused node or row, after the confirmation, and
// Ctrl+Shift+N (Explorer's New Folder) creates a folder in the shown folder, as the New Folder button does; every
// other key goes on to the view
void PrintHostSendDialog::on_browser_key(wxKeyEvent &evt, bool tree)
{
    const int code = evt.GetKeyCode();
    // The character of Ctrl+Shift+N arrives as its control code on Windows and GTK, and may arrive as the letter
    // elsewhere
    if ((code == WXK_CONTROL_N || code == 'N' || code == 'n') && evt.GetModifiers() == (wxMOD_CONTROL | wxMOD_SHIFT))
    {
        if (m_host == nullptr || m_deleting)
            return;
        wxWindow *source = tree ? m_tree : static_cast<wxDataViewCtrl *>(m_list);
        // Deferred: the name prompt and the listing afterwards must not run inside the view's own event
        CallAfter(
            [this, source]()
            {
                if (m_host == nullptr || !IsShown() || m_deleting)
                    return;
                bool complete = false;
                node_on_path(m_list_dir, complete);
                if (complete)
                    new_folder_in(m_list_dir);
                else
                    on_new_folder();
                if (IsShown())
                    source->SetFocus();
            });
        return;
    }
    if (code != WXK_DELETE || evt.GetModifiers() != wxMOD_NONE || m_host == nullptr || m_deleting)
    {
        evt.Skip();
        return;
    }
    BrowseEntry entry;
    wxWindow *source = nullptr;
    if (tree)
    {
        const PrintHostFolderNode *node = take_tree_item(m_tree->GetCurrentItem());
        if (node == nullptr)
        {
            evt.Skip();
            return;
        }
        // The top folder too, so the key on it shows why it is not deleted
        entry.folder = node->parent != nullptr ? node->parent->path : std::string();
        entry.name = node->name;
        entry.is_dir = true;
        source = m_tree;
    }
    else
    {
        const int row = take_list_item(m_list->GetCurrentItem());
        if (row < 0)
        {
            evt.Skip();
            return;
        }
        const PrintHostDirEntry &listed = m_list_entries[size_t(row)];
        entry.folder = m_list_dir;
        entry.name = listed.name;
        entry.is_dir = listed.is_dir;
        source = m_list;
    }
    // Deferred: the confirmation and the listing afterwards must not run inside the view's own event
    CallAfter([this, entry, source]() { run_delete(entry, source, false); });
}

// The folder node a menu or the Delete key acts on. When it is not the selected node it is selected first, with the
// effect of a click, so the highlight and the target agree (the right button's press and release can be on
// different rows, and macOS does not select on a right click). Null for no item and for the placeholder.
PrintHostFolderNode *PrintHostSendDialog::take_tree_item(const wxDataViewItem &item)
{
    if (!item.IsOk())
        return nullptr;
    PrintHostFolderNode *node = PrintHostFolderModel::to_node(item);
    if (node->placeholder)
        return nullptr;
    if (m_tree->GetSelection() != item)
    {
        select_tree_node(node);
        on_tree_selection();
    }
    return node;
}

// The list row a menu or the Delete key acts on, selected first as take_tree_item does; -1 for no item and for the
// "Loading..." row.
int PrintHostSendDialog::take_list_item(const wxDataViewItem &item)
{
    if (!item.IsOk() || !m_list_valid)
        return -1;
    const int row = m_list->ItemToRow(item);
    if (row < 0 || row >= int(m_list_entries.size()))
        return -1;
    if (m_list->GetSelectedRow() != row)
    {
        // Guarded as a fill is, so a platform that reports the selection does not write the box twice
        const bool was_filling = m_filling_list;
        m_filling_list = true;
        m_list->SelectRow(unsigned(row));
        m_filling_list = was_filling;
        on_list_selection();
    }
    return row;
}

// The tree's menu: on a folder, New Folder inside it and Delete; on the top folder, New Folder only. The placeholder
// and the space below the folders open none.
void PrintHostSendDialog::open_tree_menu(const wxDataViewItem &item, const wxPoint &screen_pos)
{
    if (m_host == nullptr || m_deleting)
        return;
    const PrintHostFolderNode *node = take_tree_item(item);
    if (node == nullptr)
        return;
    BrowseEntry entry;
    if (node->parent != nullptr)
    {
        entry.folder = node->parent->path;
        entry.name = node->name;
        entry.is_dir = true;
    }
    show_browser_menu(m_tree, screen_pos, &node->path, node->parent != nullptr ? &entry : nullptr);
}

// The list's menu, as Explorer's: on a row, Delete for that row only; on the space below the rows, New Folder in the
// shown folder only. None while the shown folder is not in the tree.
void PrintHostSendDialog::open_list_menu(const wxDataViewItem &item, const wxPoint &screen_pos)
{
    if (m_host == nullptr || m_deleting)
        return;
    bool complete = false;
    node_on_path(m_list_dir, complete);
    if (!complete)
        return;
    const int row = take_list_item(item);
    if (row < 0)
    {
        show_browser_menu(m_list, screen_pos, &m_list_dir, nullptr);
        return;
    }
    const PrintHostDirEntry &listed = m_list_entries[size_t(row)];
    BrowseEntry entry;
    entry.folder = m_list_dir;
    entry.name = listed.name;
    entry.is_dir = listed.is_dir;
    show_browser_menu(m_list, screen_pos, nullptr, &entry);
}

// Shows the themed menu at screen_pos, built directly with no wx menu behind it: New Folder when folder (its target)
// is given, Delete when entry is. The menu runs an item's callback while it is closing, so each item only captures
// its target (the folder for New Folder; the entry's folder, name and kind for Delete, never a row) and defers the
// action, which checks the target again when it runs.
void PrintHostSendDialog::show_browser_menu(wxDataViewCtrl *source, const wxPoint &screen_pos,
                                            const std::string *folder, const BrowseEntry *entry)
{
    auto menu = std::shared_ptr<CustomMenu>(new CustomMenu());
    if (folder != nullptr)
    {
        const int new_folder_id = wxNewId();
        menu->Append(new_folder_id, _L("New Folder"));
        const std::string target = *folder;
        menu->SetCallback(new_folder_id, [this, source, target]()
                          { CallAfter([this, source, target]() { new_folder_from_menu(target, source); }); });
    }
    if (entry != nullptr)
    {
        const int delete_id = wxNewId();
        menu->Append(delete_id, _L("Delete"));
        const BrowseEntry target = *entry;
        menu->SetCallback(delete_id, [this, source, target]()
                          { CallAfter([this, source, target]() { run_delete(target, source, false); }); });
    }
    menu->KeepAliveUntilDismissed(menu);
#ifdef _WIN32
    // The menu owns itself until a deferred release, so it must not be a child of a window that dies first: it is
    // created on the main frame, which outlives this dialog, and not on the dialog, whose teardown would delete it a
    // second time. Showing it dismisses the menu shown before, so only this one can be open.
    wxWindow *owner = wxGetApp().mainframe;
    if (owner == nullptr)
        owner = wxGetTopLevelParent(GetParent());
    if (owner == nullptr)
        owner = this;
#else
    // Created on the dialog: under the dialog's modal session only a popup whose parent is the modal dialog gets
    // mouse and keyboard input (macOS lets such a panel work while modal, GTK places and grabs it relative to the
    // dialog). The menu owns itself until a deferred release, and a menu closed by an outside click keeps owning
    // itself, so every one is recorded and release_browser_menu() detaches it before the dialog's teardown would
    // delete it a second time. Showing it dismisses the menu shown before, so only this one can be open.
    wxWindow *owner = this;
    m_created_menus.erase(std::remove_if(m_created_menus.begin(), m_created_menus.end(),
                                         [](const std::weak_ptr<CustomMenu> &created) { return created.expired(); }),
                          m_created_menus.end());
    m_created_menus.push_back(menu);
#endif
    if (!menu->GetParent())
        menu->Create(owner);
    m_browser_menu = menu;
    menu->ShowAt(screen_pos, this);
}

// Closing the dialog hides a menu that is still open, so none of its items acts on a dialog that is gone. A menu that
// had no window but this dialog to be created on is detached from it, as every menu is at shutdown, so the dialog's
// teardown does not delete a menu that owns itself.
void PrintHostSendDialog::release_browser_menu()
{
#ifndef _WIN32
    // Every menu created on this dialog and still alive is hidden when open and detached, so the dialog's teardown
    // deletes none of them. Each is then freed by its own deferred release; one closed without that release (an
    // outside click, Escape) keeps owning itself, detached, as it would on the main frame.
    for (const std::weak_ptr<CustomMenu> &created : m_created_menus)
    {
        const std::shared_ptr<CustomMenu> alive = created.lock();
        if (alive == nullptr)
            continue;
        if (alive->IsShown())
        {
            alive->Hide();
            alive->Dismiss();
        }
        if (alive->GetParent() == this)
            RemoveChild(alive.get());
    }
    m_created_menus.clear();
#endif
    const std::shared_ptr<CustomMenu> menu = m_browser_menu.lock();
    m_browser_menu.reset();
    if (menu == nullptr)
        return;
    if (menu->IsShown())
    {
        menu->Hide();
        menu->Dismiss();
    }
    if (menu->GetParent() == this)
        RemoveChild(menu.get());
}

#ifndef _WIN32
// The navigation keys of an open right-click menu that reach the dialog instead of the menu are handed to the menu, so
// Escape closes the menu and not the dialog and Enter picks the marked item and not the default button. Every other
// key, and every key while no menu is open, goes on as before.
void PrintHostSendDialog::on_menu_char_hook(wxKeyEvent &evt)
{
    const std::shared_ptr<CustomMenu> menu = m_browser_menu.lock();
    const int code = evt.GetKeyCode();
    const bool menu_key = code == WXK_ESCAPE || code == WXK_UP || code == WXK_DOWN || code == WXK_LEFT ||
                          code == WXK_RIGHT || code == WXK_RETURN || code == WXK_NUMPAD_ENTER;
    // Escape with Shift closes the menu as Escape does
    const int modifiers = code == WXK_ESCAPE ? (evt.GetModifiers() & ~wxMOD_SHIFT) : evt.GetModifiers();
    if (menu == nullptr || !menu->IsShown() || !menu_key || modifiers != wxMOD_NONE)
    {
        evt.Skip();
        return;
    }
    wxKeyEvent key(evt);
    key.SetEventType(wxEVT_KEY_DOWN);
    key.StopPropagation();
    key.SetEventObject(menu.get());
    key.SetId(menu->GetId());
    menu->GetEventHandler()->ProcessEvent(key);
}
#endif

// New Folder chosen from a menu: the folder must still be in the tree, else its parent is listed again with a line
// saying so. Nothing runs while a Delete does.
void PrintHostSendDialog::new_folder_from_menu(const std::string &folder, wxWindow *source)
{
    if (m_host == nullptr || !IsShown() || m_deleting)
        return;
    bool complete = false;
    node_on_path(folder, complete);
    if (complete)
        new_folder_in(folder);
    else
    {
        std::string parent, name;
        split_path(folder, parent, name);
        refresh_after_change(parent);
        set_status(_L("The entry is no longer listed"), StatusKind::Error, nullptr);
        BOOST_LOG_TRIVIAL(info) << "Print host upload dialog: New Folder's target is no longer listed; its parent "
                                   "was listed again";
    }
    if (IsShown())
        source->SetFocus();
}

// A Delete from a menu or the Delete key, or repeated by Retry with the confirmation already given. The entry must
// still be in its folder's listing and the top folder is refused; the user confirms; right before the first request
// the printing file is read, so a print started while the confirmation was open is seen. Then the entry is deleted,
// its folder listed again and the outcome shown. Focus returns to the view the action came from.
void PrintHostSendDialog::run_delete(const BrowseEntry &entry, wxWindow *source, bool confirmed)
{
    if (m_host == nullptr || !IsShown())
        return;
    if (m_deleting)
    {
        BOOST_LOG_TRIVIAL(info) << "Print host upload dialog: a Delete was ignored while another one runs";
        return;
    }
    m_deleting = true;
    Luminary::ScopeGuard done(
        [this, source]()
        {
            m_deleting = false;
            if (source != nullptr && IsShown())
                source->SetFocus();
        });

    if (!entry_listed(entry))
    {
        refresh_after_change(entry.folder);
        refuse_delete(_L("The entry is no longer listed"), "the entry is no longer listed", nullptr);
        return;
    }
    const std::string path = entry.path();
    if (path.empty())
    {
        refuse_delete(_L("The top folder cannot be deleted"), "the top folder", nullptr);
        return;
    }
    if (!confirmed && !confirm_delete(entry))
        return;
    clear_status();
    Update(); // paint where the confirmation was before the blocking calls

    // Unsupported means the host cannot tell, and counts as printing nothing
    std::string job;
    wxString error;
    const PrintHostBrowseResult job_result = call_hook([this, &job](wxString &err)
                                                       { return m_host->job_file(std::string(), job, err, nullptr); },
                                                       error);
    if (job_result != PrintHostBrowseResult::Ok && job_result != PrintHostBrowseResult::Unsupported)
    {
        refuse_delete(error.empty() ? _L("The printer's reply could not be read") : error,
                      "the printing file could not be read",
                      [this, entry, source]() { run_delete(entry, source, true); });
        return;
    }
    if (job_result == PrintHostBrowseResult::Ok && !job.empty() &&
        PrintHostIO::job_file_covers(job, path, entry.is_dir, m_host->names_ignore_case()))
    {
        refuse_delete(entry.is_dir ? _L("The folder holds the file the printer is printing")
                                   : _L("The printer is printing this file"),
                      "the printing file", nullptr);
        return;
    }

    PrintHostIO::DeleteTreeSummary summary;
    PrintHostBrowseResult result = PrintHostBrowseResult::Failed;
    error.clear();
    if (entry.is_dir)
        result = delete_folder(entry, error, summary);
    else
        result = call_hook([this, &path](wxString &err)
                           { return m_host->delete_entry(std::string(), path, false, err, nullptr); }, error);
    show_delete_outcome(entry, result, error, summary);
}

// The confirmation, on the send dialog: the entry's name, that the deletion is permanent, and where the entry is.
// Cancel is the default, so Enter deletes nothing.
bool PrintHostSendDialog::confirm_delete(const BrowseEntry &entry)
{
    const wxString title = entry.is_dir ? _L("Delete Folder") : _L("Delete File");
    wxString text;
    if (entry.is_dir)
        text = format_wxstr(_L("Delete the folder \"%1%\" and everything in it from the printer?"), entry.name) + "\n" +
               _L("The folder and its contents are deleted permanently. They cannot be recovered.");
    else
        text = format_wxstr(_L("Delete \"%1%\" from the printer?"), entry.name) + "\n" +
               _L("The file is deleted permanently. It cannot be recovered.");
    const std::string location = entry.folder.empty() ? std::string(BROWSE_ROOT_LABEL)
                                                      : std::string(BROWSE_ROOT_LABEL) + "/" + entry.folder;
    text += "\n" + format_wxstr(_L("Location: %1%"), location);
    InfoDialog dialog(this, title, text, false, wxYES | wxCANCEL | wxCANCEL_DEFAULT | wxICON_WARNING);
    dialog.set_caption(title);
    dialog.SetButtonLabel(wxID_YES, _L("Delete"));
    return dialog.ShowModal() == wxID_YES;
}

// A Delete refused before any request, shown inline; Retry when the refused check can be repeated
void PrintHostSendDialog::refuse_delete(const wxString &text, const char *reason, std::function<void()> retry)
{
    set_status(text, StatusKind::Error, std::move(retry));
    DBG_COUNT_LOAD("PRINTHOST_DELETE_REFUSED");
    BOOST_LOG_TRIVIAL(warning) << "Print host upload dialog: a Delete was refused before any request (" << reason
                               << ")";
}

// Deletes the folder and everything in it under a modal progress dialog on the send dialog, shown from the start and
// pulsing, with the folder's name and the count deleted so far. Its Cancel, or closing it, sets the flag the walk
// reads before every request, so the walk stops before its next request.
PrintHostBrowseResult PrintHostSendDialog::delete_folder(const BrowseEntry &entry, wxString &error,
                                                         PrintHostIO::DeleteTreeSummary &summary)
{
    std::atomic<bool> cancel{false};
    const wxString deleting = format_wxstr(_L("Deleting \"%1%\""), entry.name);
    const auto message = [&deleting](size_t done)
    {
        return deleting + "\n" + format_wxstr(_L("Deleted so far: %1%"), done);
    };
    // The generic dialog is a wx window the theming reaches; the Windows one is a native task dialog
    wxGenericProgressDialog progress(_L("Delete Folder"), message(0), 100, this,
                                     wxPD_APP_MODAL | wxPD_CAN_ABORT | wxPD_AUTO_HIDE);
    wxGetApp().UpdateDlgDarkUI(&progress);
    progress.Refresh(); // the dialog showed when it was created; the palette's colours paint from here
    progress.Bind(
        wxEVT_BUTTON,
        [&cancel](wxCommandEvent &evt)
        {
            cancel.store(true);
            evt.Skip();
        },
        wxID_CANCEL);
    progress.Pulse();
    // Called before every listing and every delete; Pulse lets the dialog take a Cancel press or its close box
    const std::function<bool(const std::string &, size_t)> on_progress =
        [&progress, &cancel, &message](const std::string &, size_t done)
    {
        if (!progress.Pulse(message(done)))
            cancel.store(true);
        return !cancel.load();
    };
    const std::string path = entry.path();
    const PrintHostBrowseResult result =
        call_hook([this, &path, &cancel, &on_progress, &summary](wxString &err)
                  { return print_host_delete_tree(*m_host, std::string(), path, err, &cancel, on_progress, summary); },
                  error, false);
    if (cancel.load())
        summary.cancelled = true;
    return result;
}

// After a delete the entry's folder is listed again, and a name box that pointed into a folder that is now gone is
// moved out of it. A delete that succeeded, or found the entry already gone, shows nothing more: the refreshed list
// and tree show the outcome. Otherwise the outcome is shown inline: a file that was not deleted, or a walk that
// stopped (part of the folder deleted, with the entry it stopped at; or a cancel or a failure before anything was
// deleted).
void PrintHostSendDialog::show_delete_outcome(const BrowseEntry &entry, PrintHostBrowseResult result,
                                              const wxString &error, const PrintHostIO::DeleteTreeSummary &summary)
{
    // Read before the refresh, which drops the deleted folder's node that the box's names are matched against
    std::string box_path;
    const bool box_inside = entry.is_dir && box_path_as_listed(box_path) &&
                            PrintHostIO::path_inside_folder(box_path, entry.path());
    refresh_after_change(entry.folder);
    if (box_inside)
        move_box_out_of(entry.path(), result);
    if (result == PrintHostBrowseResult::Ok || result == PrintHostBrowseResult::NotFound)
        return;
    const size_t deleted = summary.files_deleted + summary.folders_deleted;
    wxString text;
    if (!entry.is_dir)
        text = error.empty() ? _L("The file could not be deleted") : error;
    else if (deleted > 0)
    {
        text = _L("Only part of the folder was deleted");
        std::string stopped_folder, stopped_name;
        split_path(summary.stopped_at, stopped_folder, stopped_name);
        if (!stopped_name.empty())
            text += "\n" + from_u8(stopped_name);
        if (!summary.cancelled && !error.empty())
            text += "\n" + error;
    }
    else if (summary.cancelled)
        text = _L("The request was cancelled");
    else
        text = error.empty() ? _L("The folder could not be deleted") : error;
    set_status(text, StatusKind::Error, nullptr);
}

// Whether the entry is in the cached listing of its folder, by exact name and kind; the top folder always is.
bool PrintHostSendDialog::entry_listed(const BrowseEntry &entry) const
{
    if (entry.path().empty())
        return true;
    bool complete = false;
    const PrintHostFolderNode *folder = node_on_path(entry.folder, complete);
    if (!complete || folder->state != PrintHostFolderNode::State::Loaded)
        return false;
    return std::any_of(folder->entries.begin(), folder->entries.end(), [&entry](const PrintHostDirEntry &listed)
                       { return listed.name == entry.name && listed.is_dir == entry.is_dir; });
}

// The tree's node at path, each name matched exactly. complete is false when the path leaves the tree; the node is
// then the deepest one on the way.
PrintHostFolderNode *PrintHostSendDialog::node_on_path(const std::string &path, bool &complete) const
{
    PrintHostFolderNode *node = m_tree_model->root();
    complete = true;
    size_t start = 0;
    while (!path.empty())
    {
        const size_t end = path.find('/', start);
        const std::string name = path.substr(start, end == std::string::npos ? std::string::npos : end - start);
        PrintHostFolderNode *next = nullptr;
        for (const std::unique_ptr<PrintHostFolderNode> &child : node->children)
            if (!child->placeholder && child->name == name)
            {
                next = child.get();
                break;
            }
        if (next == nullptr)
        {
            complete = false;
            break;
        }
        node = next;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return node;
}

// Lists the folder again (or the deepest folder of its path still in the tree), dropping its cached subtree, then
// selects and shows the folder the list showed, or the nearest folder of that path still listed: a deleted folder
// that was shown, or held the shown one, gives way to its parent. The name box is left as it is.
void PrintHostSendDialog::refresh_after_change(const std::string &folder)
{
    bool complete = false;
    PrintHostFolderNode *node = node_on_path(folder, complete);
    const std::string shown = m_list_dir;
    m_tree_model->reset(node);
    wxString error;
    const PrintHostBrowseResult listed = load_node(node, node->path == shown, error);
    if (listed == PrintHostBrowseResult::Ok)
        m_tree->Expand(PrintHostFolderModel::to_item(node));
    PrintHostFolderNode *shown_node = node_on_path(shown, complete);
    select_tree_node(shown_node);
    if (listed != PrintHostBrowseResult::Ok && shown_node == node)
    {
        m_list_dir = node->path;
        fill_list(nullptr);
        update_mark();
    }
    else
        show_folder(shown_node, false);
    if (listed != PrintHostBrowseResult::Ok)
    {
        const std::string path = node->path;
        report_failure(listed, error, [this, path]() { refresh_node(m_tree_model->find(path)); });
    }
}

// The box's path, normalised, with each folder name the tree reaches replaced by the name as listed, matched as the
// tree matches a typed name (child_named: the exact name, else the only one equal ignoring case). The names past the
// tree's reach and the file name stay as typed. False for a path with a "." or ".." segment.
bool PrintHostSendDialog::box_path_as_listed(std::string &path) const
{
    std::string normalized;
    if (!PrintHostIO::normalize_path(into_u8(txt_filename->GetValue()), normalized))
        return false;
    std::string typed, name;
    split_path(normalized, typed, name);
    path.clear();
    const PrintHostFolderNode *node = m_tree_model->root();
    size_t start = 0;
    while (!typed.empty())
    {
        const size_t end = typed.find('/', start);
        const std::string segment = typed.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const PrintHostFolderNode *child = node != nullptr ? PrintHostFolderModel::child_named(node, segment) : nullptr;
        path += (child != nullptr ? child->name : segment) + "/";
        node = child;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    path += name;
    return true;
}

// After a folder's delete, a box that pointed into the folder is rewritten to the nearest folder of its path still in
// the tree, as selecting that folder writes it, so an upload does not create the deleted folder again. The box is left
// as it is while the folder still lists, and when its parent could not be listed and the delete did not succeed.
void PrintHostSendDialog::move_box_out_of(const std::string &folder, PrintHostBrowseResult result)
{
    bool complete = false;
    PrintHostFolderNode *node = node_on_path(folder, complete);
    if (complete)
        return;
    // A parent listed without the folder, or not found, proves it gone; otherwise only a delete that succeeded does
    const bool proven = node->state == PrintHostFolderNode::State::Loaded ||
                        node->state == PrintHostFolderNode::State::Missing;
    if (!proven && result != PrintHostBrowseResult::Ok)
        return;
    // A folder the printer did not find is gone as well
    while (node->state == PrintHostFolderNode::State::Missing && node->parent != nullptr)
        node = node->parent;
    write_box(node->path, box_name());
    follow_box();
    update_mark();
    DBG_COUNT_LOAD("PRINTHOST_BROWSE_BOX_REPARENTED");
    BOOST_LOG_TRIVIAL(info) << "Print host upload dialog: the name box pointed into a deleted folder; it now names "
                               "the nearest folder still listed";
}

fs::path PrintHostSendDialog::filename() const
{
    // In browse mode the path goes out normalised: forward slashes, no leading or trailing slash
    if (m_browse)
    {
        std::string normalized;
        if (PrintHostIO::check_relative_path(into_u8(txt_filename->GetValue()), m_unusable_symbols, normalized) ==
            NameIssue::None)
            return into_path(from_u8(normalized));
    }
    return into_path(txt_filename->GetValue());
}

PrintHostPostUploadAction PrintHostSendDialog::post_action() const
{
    return post_upload_action;
}

std::string PrintHostSendDialog::group() const
{
    if (combo_groups == nullptr)
    {
        return "";
    }
    else
    {
        wxString group = combo_groups->GetValue();
        return into_u8(group);
    }
}

std::string PrintHostSendDialog::storage() const
{
    if (!combo_storage)
        return DSKY::format("%1%", m_preselected_storage);
    if (combo_storage->GetSelection() < 0 || combo_storage->GetSelection() >= int(m_paths.size()))
        return {};
    return into_u8(m_paths[combo_storage->GetSelection()]);
}

void PrintHostSendDialog::EndModal(int ret)
{
    release_browser_menu();
    if (ret == wxID_OK)
    {
        // Persist path and print settings
        wxString path = txt_filename->GetValue();
        if (m_browse)
        {
            // The directory part of the normalised path, as filename() returns it
            std::string normalized;
            if (PrintHostIO::check_relative_path(into_u8(path), m_unusable_symbols, normalized) == NameIssue::None)
                path = from_u8(normalized);
        }
        int last_slash = path.Find('/', true);
        if (last_slash == wxNOT_FOUND)
            path.clear();
        else
            path = path.SubString(0, last_slash);

        AppConfig *app_config = wxGetApp().app_config;
        app_config->set("recent", CONFIG_KEY_PATH, into_u8(path));

        if (combo_groups != nullptr)
        {
            wxString group = combo_groups->GetValue();
            app_config->set("recent", CONFIG_KEY_GROUP, into_u8(group));
        }
        if (combo_storage != nullptr)
        {
            wxString storage = combo_storage->GetValue();
            app_config->set("recent", CONFIG_KEY_STORAGE, into_u8(storage));
        }
    }

    if (m_browse)
    {
        // The sash is kept however the dialog closes, in em so a DPI change keeps the proportion
        wxGetApp().app_config->set("recent", CONFIG_KEY_BROWSE_SASH,
                                   format_sash_em(m_splitter->GetSashPosition(), wxGetApp().em_unit()));
        // No background peek runs after an upload button, Cancel or the close box
        cancel_peeks();
        // The host is not used past this point; a deferred listing still queued finds no host
        m_host = nullptr;
    }

    MsgDialog::EndModal(ret);
}

// The same release for a dialog destroyed without EndModal; the timer stops before the dialog goes
PrintHostSendDialog::~PrintHostSendDialog()
{
    if (m_peek_timer != nullptr)
        m_peek_timer->Stop();
    release_browser_menu();
}

wxDEFINE_EVENT(EVT_PRINTHOST_PROGRESS, PrintHostQueueDialog::Event);
wxDEFINE_EVENT(EVT_PRINTHOST_ERROR, PrintHostQueueDialog::Event);
wxDEFINE_EVENT(EVT_PRINTHOST_CANCEL, PrintHostQueueDialog::Event);
wxDEFINE_EVENT(EVT_PRINTHOST_INFO, PrintHostQueueDialog::Event);

PrintHostQueueDialog::Event::Event(wxEventType eventType, int winid, size_t job_id)
    : wxEvent(winid, eventType), job_id(job_id)
{
}

PrintHostQueueDialog::Event::Event(wxEventType eventType, int winid, size_t job_id, int progress)
    : wxEvent(winid, eventType), job_id(job_id), progress(progress)
{
}

PrintHostQueueDialog::Event::Event(wxEventType eventType, int winid, size_t job_id, wxString error)
    : wxEvent(winid, eventType), job_id(job_id), status(std::move(error))
{
}

PrintHostQueueDialog::Event::Event(wxEventType eventType, int winid, size_t job_id, wxString tag, wxString status)
    : wxEvent(winid, eventType), job_id(job_id), tag(std::move(tag)), status(std::move(status))
{
}

wxEvent *PrintHostQueueDialog::Event::Clone() const
{
    return new Event(*this);
}

PrintHostQueueDialog::PrintHostQueueDialog(wxWindow *parent)
    : DPIDialog(parent, wxID_ANY, _L("Print host upload queue"), wxDefaultPosition, wxDefaultSize,
                wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER)
    , on_progress_evt(this, EVT_PRINTHOST_PROGRESS, &PrintHostQueueDialog::on_progress, this)
    , on_error_evt(this, EVT_PRINTHOST_ERROR, &PrintHostQueueDialog::on_error, this)
    , on_cancel_evt(this, EVT_PRINTHOST_CANCEL, &PrintHostQueueDialog::on_cancel, this)
    , on_info_evt(this, EVT_PRINTHOST_INFO, &PrintHostQueueDialog::on_info, this)
{
    const auto em = GetTextExtent("m").x;

    auto *topsizer = new wxBoxSizer(wxVERTICAL);

    std::vector<int> widths;
    widths.reserve(7);
    if (!load_user_data(UDT_COLS, widths))
    {
        widths.clear();
        for (size_t i = 0; i < 7; i++)
            widths.push_back(-1);
    }

    job_list = new wxDataViewListCtrl(this, wxID_ANY);

    // MSW DarkMode: workaround for the selected item in the list
    auto append_text_column = [this](const wxString &label, int width, wxAlignment align = wxALIGN_LEFT,
                                     int flags = wxDATAVIEW_COL_RESIZABLE | wxDATAVIEW_COL_SORTABLE)
    {
#ifdef _WIN32
        job_list->AppendColumn(
            new wxDataViewColumn(label, new TextRenderer(), job_list->GetColumnCount(), width, align, flags));
#else
        job_list->AppendTextColumn(label, wxDATAVIEW_CELL_INERT, width, align, flags);
#endif
    };

    // Note: Keep these in sync with Column
    append_text_column(_L("ID"), widths[0]);
    job_list->AppendProgressColumn(_L("Progress"), wxDATAVIEW_CELL_INERT, widths[1], wxALIGN_LEFT,
                                   wxDATAVIEW_COL_RESIZABLE | wxDATAVIEW_COL_SORTABLE);
    append_text_column(_L("Status"), widths[2]);
    append_text_column(_L("Host"), widths[3]);
    append_text_column(_CTX(L_CONTEXT("Size", "OfFile"), "OfFile"), widths[4]);
    append_text_column(_L("Filename"), widths[5]);
    append_text_column(_L("Message"), widths[6]);
    //append_text_column(_L("Error Message"), -1, wxALIGN_CENTER, wxDATAVIEW_COL_HIDDEN);

    auto *btnsizer = new wxBoxSizer(wxHORIZONTAL);
    btn_cancel = new wxButton(this, wxID_DELETE, _L("Cancel selected"));
    btn_cancel->Disable();
    btn_error = new wxButton(this, wxID_ANY, _L("Show error message"));
    btn_error->Disable();
    // Note: The label needs to be present, otherwise we get accelerator bugs on Mac
    auto *btn_close = new wxButton(this, wxID_CANCEL, _L("Close"));
    btnsizer->Add(btn_cancel, 0, wxRIGHT, em / 2);
    btnsizer->Add(btn_error, 0);
    btnsizer->AddStretchSpacer();
    btnsizer->Add(btn_close);

    topsizer->Add(job_list, 1, wxEXPAND | wxBOTTOM, em / 2);
    topsizer->Add(btnsizer, 0, wxEXPAND);
    SetSizer(topsizer);

    wxGetApp().UpdateDlgDarkUI(this);
    wxGetApp().UpdateDVCDarkUI(job_list);

    std::vector<int> size;
    SetSize(load_user_data(UDT_SIZE, size) ? wxSize(size[0] * em, size[1] * em) : wxSize(HEIGHT * em, WIDTH * em));

    Bind(wxEVT_SIZE,
         [this](wxSizeEvent &evt)
         {
             OnSize(evt);
             save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS);
         });

    std::vector<int> pos;
    if (load_user_data(UDT_POSITION, pos))
        SetPosition(wxPoint(pos[0], pos[1]));

    Bind(wxEVT_MOVE, [this](wxMoveEvent &evt) { save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS); });

    job_list->Bind(wxEVT_DATAVIEW_SELECTION_CHANGED, [this](wxDataViewEvent &) { on_list_select(); });

    btn_cancel->Bind(wxEVT_BUTTON,
                     [this](wxCommandEvent &)
                     {
                         int selected = job_list->GetSelectedRow();
                         if (selected == wxNOT_FOUND)
                         {
                             return;
                         }

                         const JobState state = get_state(selected);
                         if (state < ST_ERROR)
                         {
                             DSKY::wxGetApp().printhost_job_queue().cancel(selected);
                         }
                     });

    btn_error->Bind(wxEVT_BUTTON,
                    [this](wxCommandEvent &)
                    {
                        int selected = job_list->GetSelectedRow();
                        if (selected == wxNOT_FOUND)
                        {
                            return;
                        }
                        DSKY::show_error(nullptr, job_list->GetTextValue(selected, COL_ERRORMSG));
                    });
}

void PrintHostQueueDialog::append_job(const PrintHostJob &job)
{
    wxCHECK_RET(!job.empty(), "PrintHostQueueDialog: Attempt to append an empty job");

    wxVector<wxVariant> fields;
    fields.push_back(wxVariant(wxString::Format("%d", job_list->GetItemCount() + 1)));
    fields.push_back(wxVariant(0));
    fields.push_back(wxVariant(_L("Enqueued")));
    fields.push_back(wxVariant(job.printhost->get_host()));
    boost::system::error_code ec;
    boost::uintmax_t size_i = boost::filesystem::file_size(job.upload_data.source_path, ec);
    std::stringstream stream;
    if (ec)
    {
        stream << "unknown";
        size_i = 0;
        BOOST_LOG_TRIVIAL(error) << ec.message();
    }
    else
        stream << std::fixed << std::setprecision(2) << ((float) size_i / 1024 / 1024) << "MB";
    fields.push_back(wxVariant(stream.str()));
    fields.push_back(wxVariant(from_path(job.upload_data.upload_path)));
    fields.push_back(wxVariant(""));
    job_list->AppendItem(fields, static_cast<wxUIntPtr>(ST_NEW));
    // Both strings are UTF-8 encoded.
    upload_names.emplace_back(job.printhost->get_host(), job.upload_data.upload_path.string());

    wxGetApp().notification_manager()->push_upload_job_notification(job_list->GetItemCount(),
                                                                    (float) size_i / 1024 / 1024,
                                                                    job.upload_data.upload_path.string(),
                                                                    job.printhost->get_notification_host());
}

void PrintHostQueueDialog::on_dpi_changed(const wxRect &suggested_rect)
{
    const int &em = em_unit();

    msw_buttons_rescale(this, em, {wxID_DELETE, wxID_CANCEL, btn_error->GetId()});

    SetMinSize(wxSize(HEIGHT * em, WIDTH * em));

    Fit();
    Refresh();

    save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS);
}

void PrintHostQueueDialog::on_sys_color_changed()
{
#ifdef _WIN32
    wxGetApp().UpdateDlgDarkUI(this);
    wxGetApp().UpdateDVCDarkUI(job_list);
#endif
}

PrintHostQueueDialog::JobState PrintHostQueueDialog::get_state(int idx)
{
    wxCHECK_MSG(idx >= 0 && idx < job_list->GetItemCount(), ST_ERROR, "Out of bounds access to job list");
    return static_cast<JobState>(job_list->GetItemData(job_list->RowToItem(idx)));
}

void PrintHostQueueDialog::set_state(int idx, JobState state)
{
    wxCHECK_RET(idx >= 0 && idx < job_list->GetItemCount(), "Out of bounds access to job list");
    job_list->SetItemData(job_list->RowToItem(idx), static_cast<wxUIntPtr>(state));

    switch (state)
    {
    case ST_NEW:
        job_list->SetValue(_L("Enqueued"), idx, COL_STATUS);
        break;
    case ST_PROGRESS:
        job_list->SetValue(_L("Uploading"), idx, COL_STATUS);
        break;
    case ST_ERROR:
        job_list->SetValue(_L("Error"), idx, COL_STATUS);
        break;
    case ST_CANCELLING:
        job_list->SetValue(_L("Cancelling"), idx, COL_STATUS);
        break;
    case ST_CANCELLED:
        job_list->SetValue(_L("Cancelled"), idx, COL_STATUS);
        break;
    case ST_COMPLETED:
        job_list->SetValue(_L("Completed"), idx, COL_STATUS);
        break;
    }
    // This might be ambigous call, but user data needs to be saved time to time
    save_user_data(UDT_SIZE | UDT_POSITION | UDT_COLS);
}

void PrintHostQueueDialog::on_list_select()
{
    int selected = job_list->GetSelectedRow();
    if (selected != wxNOT_FOUND)
    {
        const JobState state = get_state(selected);
        btn_cancel->Enable(state < ST_ERROR);
        btn_error->Enable(state == ST_ERROR);
        Layout();
    }
    else
    {
        btn_cancel->Disable();
    }
}

void PrintHostQueueDialog::on_progress(Event &evt)
{
    wxCHECK_RET(evt.job_id < (size_t) job_list->GetItemCount(), "Out of bounds access to job list");

    if (evt.progress < 100)
    {
        set_state(evt.job_id, ST_PROGRESS);
        job_list->SetValue(wxVariant(evt.progress), evt.job_id, COL_PROGRESS);
    }
    else if (get_state(evt.job_id) != ST_COMPLETED)
    {
        set_state(evt.job_id, ST_COMPLETED);
        job_list->SetValue(wxVariant(100), evt.job_id, COL_PROGRESS);

        // Offer to switch to the Printer tab if available and not already viewing it
        MainFrame *mainframe = wxGetApp().mainframe;
        if (mainframe && mainframe->get_printer_webview_tab_added() && mainframe->m_modern_tabbar &&
            !mainframe->m_modern_tabbar->IsSelected(ModernTabBar::TAB_PRINTER_WEBVIEW))
        {
            std::string pref = wxGetApp().app_config->has("switch_to_printer_tab_after_upload")
                                   ? wxGetApp().app_config->get("switch_to_printer_tab_after_upload")
                                   : "ask";

            if (pref == "always")
            {
                mainframe->m_modern_tabbar->SelectPrinterWebViewTab();
            }
            else if (pref != "never")
            {
                RichMessageDialogBase dlg(mainframe,
                                          _L("Upload complete. Would you like to switch to the Printer tab?"),
                                          _L("Upload Complete"), wxYES_NO | wxICON_QUESTION);
                dlg.ShowCheckBox(_L("Remember my choice"));

                // Ensure dialog is wide enough for the single-line message
                wxSize sz = dlg.GetSize();
                int min_w = wxGetApp().em_unit() * 50;
                if (sz.GetWidth() < min_w)
                {
                    dlg.SetSize(min_w, sz.GetHeight());
                    dlg.CenterOnParent();
                }

                if (dlg.ShowModal() == wxID_YES)
                {
                    mainframe->m_modern_tabbar->SelectPrinterWebViewTab();
                    if (dlg.IsCheckBoxChecked())
                        wxGetApp().app_config->set("switch_to_printer_tab_after_upload", "always");
                }
                else
                {
                    if (dlg.IsCheckBoxChecked())
                        wxGetApp().app_config->set("switch_to_printer_tab_after_upload", "never");
                }
            }
        }
    }

    on_list_select();

    if (evt.progress > 0)
    {
        wxVariant nm, hst;
        job_list->GetValue(nm, evt.job_id, COL_FILENAME);
        job_list->GetValue(hst, evt.job_id, COL_HOST);
        const std::string &nm_str = into_u8(nm.GetString());
        const std::string &hst_str = into_u8(hst.GetString());
        wxGetApp().notification_manager()->set_upload_job_notification_percentage(evt.job_id + 1, nm_str, hst_str,
                                                                                  evt.progress / 100.f);
    }
}

void PrintHostQueueDialog::on_error(Event &evt)
{
    wxCHECK_RET(evt.job_id < (size_t) job_list->GetItemCount(), "Out of bounds access to job list");

    set_state(evt.job_id, ST_ERROR);

    auto errormsg = format_wxstr("%1%\n%2%", _L("Error uploading to print host") + ":", evt.status);
    job_list->SetValue(wxVariant(0), evt.job_id, COL_PROGRESS);
    job_list->SetValue(wxVariant(errormsg), evt.job_id,
                       COL_ERRORMSG); // Stashes the error message into a hidden column for later

    on_list_select();

    DSKY::show_error(nullptr, errormsg);

    wxVariant nm, hst;
    job_list->GetValue(nm, evt.job_id, COL_FILENAME);
    job_list->GetValue(hst, evt.job_id, COL_HOST);
    wxGetApp().notification_manager()->upload_job_notification_show_error(evt.job_id + 1, into_u8(nm.GetString()),
                                                                          into_u8(hst.GetString()));
}

void PrintHostQueueDialog::on_cancel(Event &evt)
{
    wxCHECK_RET(evt.job_id < (size_t) job_list->GetItemCount(), "Out of bounds access to job list");

    set_state(evt.job_id, ST_CANCELLED);
    job_list->SetValue(wxVariant(0), evt.job_id, COL_PROGRESS);

    on_list_select();

    wxVariant nm, hst;
    job_list->GetValue(nm, evt.job_id, COL_FILENAME);
    job_list->GetValue(hst, evt.job_id, COL_HOST);
    wxGetApp().notification_manager()->upload_job_notification_show_canceled(evt.job_id + 1, into_u8(nm.GetString()),
                                                                             into_u8(hst.GetString()));
}

void PrintHostQueueDialog::on_info(Event &evt)
{
    wxCHECK_RET(evt.job_id < (size_t) job_list->GetItemCount(), "Out of bounds access to job list");

    if (evt.tag == L"resolve")
    {
        wxVariant hst(evt.status);
        job_list->SetValue(hst, evt.job_id, COL_HOST);
        wxGetApp().notification_manager()->set_upload_job_notification_host(evt.job_id + 1, into_u8(evt.status));
    }
    else if (evt.tag == L"complete")
    {
        wxVariant hst(evt.status);
        job_list->SetValue(hst, evt.job_id, COL_ERRORMSG);
        wxGetApp().notification_manager()->set_upload_job_notification_completed(evt.job_id + 1);
        wxGetApp().notification_manager()->set_upload_job_notification_status(evt.job_id + 1, into_u8(evt.status));
    }
    else if (evt.tag == L"complete_with_warning")
    {
        wxVariant hst(evt.status);
        job_list->SetValue(hst, evt.job_id, COL_ERRORMSG);
        wxGetApp().notification_manager()->set_upload_job_notification_completed_with_warning(evt.job_id + 1);
        wxGetApp().notification_manager()->set_upload_job_notification_status(evt.job_id + 1, into_u8(evt.status));
    }
    else if (evt.tag == L"set_complete_off")
    {
        wxGetApp().notification_manager()->set_upload_job_notification_comp_on_100(evt.job_id + 1, false);
    }
}

void PrintHostQueueDialog::get_active_jobs(std::vector<std::pair<std::string, std::string>> &ret)
{
    int ic = job_list->GetItemCount();
    for (int i = 0; i < ic; i++)
    {
        auto item = job_list->RowToItem(i);
        auto data = job_list->GetItemData(item);
        JobState st = static_cast<JobState>(data);
        if (st == JobState::ST_NEW || st == JobState::ST_PROGRESS)
            ret.emplace_back(upload_names[i]);
    }
}
void PrintHostQueueDialog::save_user_data(int udt)
{
    const auto em = GetTextExtent("m").x;
    auto *app_config = wxGetApp().app_config;
    if (udt & UserDataType::UDT_SIZE)
    {
        app_config->set("print_host_queue_dialog_height", std::to_string(this->GetSize().x / em));
        app_config->set("print_host_queue_dialog_width", std::to_string(this->GetSize().y / em));
    }
    if (udt & UserDataType::UDT_POSITION)
    {
        app_config->set("print_host_queue_dialog_x", std::to_string(this->GetPosition().x));
        app_config->set("print_host_queue_dialog_y", std::to_string(this->GetPosition().y));
    }
    if (udt & UserDataType::UDT_COLS)
    {
        for (size_t i = 0; i < job_list->GetColumnCount() - 1; i++)
        {
            app_config->set("print_host_queue_dialog_column_" + std::to_string(i),
                            std::to_string(job_list->GetColumn(i)->GetWidth()));
        }
    }
}
bool PrintHostQueueDialog::load_user_data(int udt, std::vector<int> &vector)
{
    auto *app_config = wxGetApp().app_config;
    auto hasget = [app_config](const std::string &name, std::vector<int> &vector) -> bool
    {
        if (app_config->has(name))
        {
            std::string val = app_config->get(name);
            if (!val.empty() || val[0] != '\0')
            {
                vector.push_back(std::stoi(val));
                return true;
            }
        }
        return false;
    };
    if (udt & UserDataType::UDT_SIZE)
    {
        if (!hasget("print_host_queue_dialog_height", vector))
            return false;
        if (!hasget("print_host_queue_dialog_width", vector))
            return false;
    }
    if (udt & UserDataType::UDT_POSITION)
    {
        if (!hasget("print_host_queue_dialog_x", vector))
            return false;
        if (!hasget("print_host_queue_dialog_y", vector))
            return false;
    }
    if (udt & UserDataType::UDT_COLS)
    {
        for (size_t i = 0; i < 7; i++)
        {
            if (!hasget("print_host_queue_dialog_column_" + std::to_string(i), vector))
                return false;
        }
    }
    return true;
}
} // namespace DSKY
